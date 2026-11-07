#include "kagune/kagune.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

#include <poll.h>
#include <unistd.h>

#include <functional>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

using kagune::Loop;
using kagune::LoopOptions;

namespace
{
    // Completion that counts its CQEs and calls a function
    class TestCompletion : public kagune::detail::Completion
    {
    public:
        void complete(int res, uint32_t flags) override
        {
            calls++;

            if (function)
            {
                function(res, flags);
            }
        }

        std::function<void(int, uint32_t)> function;
        int calls = 0;
    };

    // Pipe that closes itself
    struct Pipe
    {
        Pipe()
        {
            KAGUNE_CHECK(::pipe(fds) == 0);
        }

        ~Pipe()
        {
            ::close(fds[0]);
            ::close(fds[1]);
        }

        int fds[2];
    };

    LoopOptions small_loop(unsigned entries = 64)
    {
        return {.entries = entries, .buffer_count = 16, .buffer_size = 2048};
    }
} // namespace

KAGUNE_TEST(empty_run_returns)
{
    Loop loop(small_loop());

    loop.run();
    loop.wait();
}

KAGUNE_TEST(ticks_run_in_order)
{
    Loop loop(small_loop());
    std::vector<int> order;

    loop.next_tick([&]
    {
        order.push_back(1);
        loop.next_tick([&] { order.push_back(3); });
    });
    loop.next_tick([&] { order.push_back(2); });

    loop.run();

    KAGUNE_CHECK((order == std::vector<int>{1, 2, 3}));
}

KAGUNE_TEST(completion_is_dispatched)
{
    Loop loop(small_loop());
    TestCompletion completion;

    io_uring_prep_nop(loop.get_sqe(&completion));
    loop.run();

    KAGUNE_CHECK(completion.calls == 1);
}

KAGUNE_TEST(full_queue_is_submitted)
{
    Loop loop(small_loop(8));
    TestCompletion completion;

    for (int index = 0; index < 5000; index++)
    {
        io_uring_prep_nop(loop.get_sqe(&completion));
    }

    loop.run();

    KAGUNE_CHECK(completion.calls == 5000);
}

KAGUNE_TEST(completion_can_rearm)
{
    Loop loop(small_loop());
    TestCompletion completion;

    completion.function = [&](int, uint32_t)
    {
        if (completion.calls < 1000)
        {
            io_uring_prep_nop(loop.get_sqe(&completion));
        }
    };

    io_uring_prep_nop(loop.get_sqe(&completion));
    loop.run();

    KAGUNE_CHECK(completion.calls == 1000);
}

KAGUNE_TEST(multishot_counts_pending_until_cancel)
{
    Pipe pipe;
    Loop loop(small_loop());
    TestCompletion poll;
    int events = 0;
    char byte;

    poll.function = [&](int, uint32_t flags)
    {
        if (!(flags & IORING_CQE_F_MORE))
        {
            return;
        }

        KAGUNE_CHECK(::read(pipe.fds[0], &byte, 1) == 1);

        if (++events < 3)
        {
            KAGUNE_CHECK(::write(pipe.fds[1], "x", 1) == 1);
        }
        else
        {
            loop.cancel(&poll);
        }
    };

    io_uring_prep_poll_multishot(loop.get_sqe(&poll), pipe.fds[0], POLLIN);
    KAGUNE_CHECK(::write(pipe.fds[1], "x", 1) == 1);

    loop.run();

    KAGUNE_CHECK(events == 3);
    KAGUNE_CHECK(poll.calls == 4);
}

KAGUNE_TEST(stop_in_completion_leaves_pending)
{
    Pipe pipe;
    Loop loop(small_loop());
    TestCompletion read;
    TestCompletion nop;
    char byte;

    nop.function = [&](int, uint32_t) { loop.stop(); };

    io_uring_prep_read(loop.get_sqe(&read), pipe.fds[0], &byte, 1, 0);
    io_uring_prep_nop(loop.get_sqe(&nop));

    loop.run();

    KAGUNE_CHECK(nop.calls == 1);
    KAGUNE_CHECK(read.calls == 0);
}

KAGUNE_TEST(stop_in_tick_does_not_block)
{
    Pipe pipe;
    Loop loop(small_loop());
    TestCompletion read;
    char byte;

    io_uring_prep_read(loop.get_sqe(&read), pipe.fds[0], &byte, 1, 0);
    loop.next_tick([&] { loop.stop(); });

    loop.run();

    KAGUNE_CHECK(read.calls == 0);
}

KAGUNE_TEST(exception_does_not_dispatch_twice)
{
    Loop loop(small_loop());
    TestCompletion first;
    TestCompletion second;
    bool thrown = false;

    first.function = [](int, uint32_t) { throw std::runtime_error("test"); };

    io_uring_prep_nop(loop.get_sqe(&first));
    io_uring_prep_nop(loop.get_sqe(&second));

    try
    {
        loop.run();
    }
    catch (const std::runtime_error &)
    {
        thrown = true;
    }

    loop.run();

    KAGUNE_CHECK(thrown);
    KAGUNE_CHECK(first.calls == 1);
    KAGUNE_CHECK(second.calls == 1);
}

KAGUNE_TEST(exception_in_tick_keeps_the_rest)
{
    Loop loop(small_loop());
    int count = 0;

    loop.next_tick([] { throw std::runtime_error("test"); });
    loop.next_tick([&] { count++; });

    try
    {
        loop.run();
    }
    catch (const std::runtime_error &)
    {
    }

    loop.run();

    KAGUNE_CHECK(count == 1);
}

KAGUNE_TEST(ticks_do_not_starve_io)
{
    Pipe pipe;
    Loop loop(small_loop());
    TestCompletion read;
    char byte;

    read.function = [&](int, uint32_t) { loop.stop(); };
    io_uring_prep_read(loop.get_sqe(&read), pipe.fds[0], &byte, 1, 0);

    std::function<void()> spin = [&] { loop.next_tick(spin); };
    loop.next_tick(spin);

    std::thread writer([&]
    {
        ::usleep(50000);
        KAGUNE_CHECK(::write(pipe.fds[1], "x", 1) == 1);
    });

    loop.run();
    writer.join();

    KAGUNE_CHECK(read.calls == 1);
}

KAGUNE_TEST(blocked_loop_wakes_for_io)
{
    Pipe pipe;
    Loop loop(small_loop());
    TestCompletion read;
    char byte = 0;

    io_uring_prep_read(loop.get_sqe(&read), pipe.fds[0], &byte, 1, 0);

    std::thread writer([&]
    {
        ::usleep(50000);
        KAGUNE_CHECK(::write(pipe.fds[1], "x", 1) == 1);
    });

    loop.run();
    writer.join();

    KAGUNE_CHECK(byte == 'x');
}

KAGUNE_TEST(other_thread_is_rejected)
{
    Loop loop(small_loop());
    TestCompletion completion;
    bool thrown = false;

    std::thread other([&]
    {
        io_uring_prep_nop(loop.get_sqe(&completion));

        try
        {
            loop.wait();
        }
        catch (const std::system_error &)
        {
            thrown = true;
        }
    });

    other.join();

    KAGUNE_CHECK(thrown);
}

KAGUNE_TEST(cpu_option_pins_the_thread)
{
    std::thread other([]
    {
        Loop loop({.entries = 64, .buffer_count = 16, .buffer_size = 2048, .cpu = 0});

        cpu_set_t cpus;
        KAGUNE_CHECK(::sched_getaffinity(0, sizeof(cpus), &cpus) == 0);
        KAGUNE_CHECK(CPU_COUNT(&cpus) == 1);
        KAGUNE_CHECK(CPU_ISSET(0, &cpus));
    });

    other.join();
}

KAGUNE_TEST(post_runs_on_the_loop_thread)
{
    Pipe pipe;
    Loop loop(small_loop());
    TestCompletion read;
    std::thread::id ran_on;
    char byte;

    // A read that never ends, so the loop sleeps until the post wakes it
    io_uring_prep_read(loop.get_sqe(&read), pipe.fds[0], &byte, 1, 0);

    std::thread other([&]
    {
        ::usleep(30000);

        loop.post([&]
        {
            ran_on = std::this_thread::get_id();
            loop.stop();
        });
    });

    loop.run();
    other.join();

    KAGUNE_CHECK(ran_on == std::this_thread::get_id());
}

KAGUNE_TEST(posts_keep_their_order)
{
    Pipe pipe;
    Loop loop(small_loop());
    TestCompletion read;
    std::vector<int> order;
    char byte;

    io_uring_prep_read(loop.get_sqe(&read), pipe.fds[0], &byte, 1, 0);

    std::thread other([&]
    {
        for (int index = 0; index < 10000; index++)
        {
            loop.post([&order, &loop, index]
            {
                order.push_back(index);

                if (index == 9999)
                {
                    loop.stop();
                }
            });
        }
    });

    loop.run();
    other.join();

    KAGUNE_CHECK(order.size() == 10000);

    for (int index = 0; index < 10000; index++)
    {
        KAGUNE_CHECK(order[index] == index);
    }
}

KAGUNE_TEST(post_can_come_before_run)
{
    Pipe pipe;
    Loop loop(small_loop());
    TestCompletion read;
    char byte;
    int count = 0;

    io_uring_prep_read(loop.get_sqe(&read), pipe.fds[0], &byte, 1, 0);

    loop.post([&]
    {
        count++;
        loop.stop();
    });

    loop.run();

    KAGUNE_CHECK(count == 1);
}

KAGUNE_TEST(post_does_not_keep_run_alive)
{
    Loop loop(small_loop());

    loop.run();
    loop.wait();
}

KAGUNE_TEST(post_works_with_sqpoll)
{
    Pipe pipe;
    Loop loop({.entries = 64, .buffer_count = 16, .buffer_size = 2048, .submit_mode = kagune::SubmitMode::Sqpoll});
    TestCompletion read;
    char byte;
    int count = 0;

    io_uring_prep_read(loop.get_sqe(&read), pipe.fds[0], &byte, 1, 0);

    std::thread other([&]
    {
        ::usleep(10000);

        loop.post([&]
        {
            count++;
            loop.stop();
        });
    });

    loop.run();
    other.join();

    KAGUNE_CHECK(count == 1);
}
