#include "tsunagi/tsunagi.hpp"
#include "support/big_buffer.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using tsunagi::Buffer;
using tsunagi::Loop;
using tsunagi::LoopOptions;
using tsunagi::RecvMode;
using tsunagi::WriteMode;
using tsunagi::net::tcp::AcceptResult;
using tsunagi::net::tcp::Listener;
using tsunagi::net::tcp::RecvCallback;
using tsunagi::net::tcp::RecvResult;
using tsunagi::net::tcp::Stream;
using tsunagi::net::tcp::WriteResult;
using tsunagi::test::BigBuffer;
using tsunagi::test::connect_to;
using tsunagi::test::port_of;
using tsunagi::test::random_bytes;
using tsunagi::test::read_all;
using tsunagi::test::socket_pair;
using tsunagi::test::write_all;

namespace
{
    constexpr LoopOptions kSmallLoop{.entries = 64, .buffer_count = 16, .buffer_size = 1024};
    constexpr LoopOptions kTinyRing{.entries = 64, .buffer_count = 4, .buffer_size = 1024};
    constexpr LoopOptions kBigLoop{.entries = 256, .buffer_count = 64, .buffer_size = 4096};

    // Get the error of a function that must throw
    template <typename Function>
    int error_of(Function function)
    {
        try
        {
            function();
        }
        catch (const std::system_error &error)
        {
            return error.code().value();
        }

        return 0;
    }

    // Send everything back and close when the peer is done and all of it is written
    void echo(WriteMode mode, std::size_t size)
    {
        Loop loop(kBigLoop);
        auto pair = socket_pair();
        Stream stream(loop, pair.server);
        std::string data = random_bytes(size, 2);
        std::string result;
        std::size_t received = 0;
        std::size_t written = 0;
        bool finished = false;

        std::thread writer([&]
        {
            write_all(pair.client, data);
            ::shutdown(pair.client, SHUT_WR);
        });

        std::thread reader([&] { result = read_all(pair.client, data.size()); });

        stream.on_recv([&](RecvResult chunk)
        {
            TSUNAGI_CHECK(chunk.has_value());

            if (chunk->empty())
            {
                finished = true;

                if (written == received)
                {
                    stream.close();
                }

                return;
            }

            received += chunk->size();

            stream.write(std::move(*chunk), [&](WriteResult count)
            {
                TSUNAGI_CHECK(count.has_value());
                written += *count;

                if (finished && written == received)
                {
                    stream.close();
                }
            }, mode);
        });

        loop.run();
        writer.join();
        reader.join();

        TSUNAGI_CHECK(result == data);
        TSUNAGI_CHECK(loop.buffers().available() == kBigLoop.buffer_count);

        ::close(pair.client);
    }
} // namespace

TSUNAGI_TEST(recv_gets_data_and_end)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string received;
    int ends = 0;

    stream.on_recv([&](RecvResult chunk)
    {
        TSUNAGI_CHECK(chunk.has_value());

        if (chunk->empty())
        {
            ends++;
        }
        else
        {
            received += chunk->data();
        }
    });

    write_all(pair.client, "hello");
    ::close(pair.client);

    loop.run();

    TSUNAGI_CHECK(received == "hello");
    TSUNAGI_CHECK(ends == 1);
    TSUNAGI_CHECK(loop.buffers().available() == kSmallLoop.buffer_count);
}

TSUNAGI_TEST(echo_keeps_data_in_normal_mode)
{
    echo(WriteMode::Normal, 5 << 20);
}

TSUNAGI_TEST(echo_keeps_data_in_zctx_mode)
{
    echo(WriteMode::Zctx, 5 << 20);
}

TSUNAGI_TEST(echo_keeps_data_in_coalesced_mode)
{
    echo(WriteMode::Coalesced, 5 << 20);
}

TSUNAGI_TEST(writes_keep_their_order)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::deque<std::string> chunks;
    std::string expected;
    std::string result;
    std::vector<int> order;

    for (int index = 0; index < 20; index++)
    {
        chunks.push_back(random_bytes(1 << 20, index + 10));
        expected += chunks.back();
    }

    for (int index = 0; index < 20; index++)
    {
        WriteMode mode = index % 2 ? WriteMode::Zctx : WriteMode::Normal;

        stream.write(chunks[index], [&order, index, size = chunks[index].size()](WriteResult count)
        {
            TSUNAGI_CHECK(count.has_value());
            TSUNAGI_CHECK(*count == size);
            order.push_back(index);
        }, mode);
    }

    std::thread reader([&] { result = read_all(pair.client, expected.size()); });

    loop.run();
    reader.join();

    TSUNAGI_CHECK(result == expected);

    for (int index = 0; index < 20; index++)
    {
        TSUNAGI_CHECK(order[index] == index);
    }

    ::close(pair.client);
}

TSUNAGI_TEST(one_write_can_be_more_than_four_gigabytes)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    BigBuffer buffer;
    std::size_t written = 0;
    std::size_t received = 0;

    // The peer only counts, MSG_TRUNC drops the bytes in the kernel
    std::thread reader([&]
    {
        ssize_t count = 0;

        while ((count = ::recv(pair.client, nullptr, 16 << 20, MSG_TRUNC)) > 0)
        {
            received += static_cast<std::size_t>(count);
        }
    });

    stream.write(buffer.view(), [&](WriteResult count)
    {
        written = count.value_or(0);
        stream.close();
    });

    loop.run();
    reader.join();
    ::close(pair.client);

    TSUNAGI_CHECK(written == BigBuffer::kSize && received == BigBuffer::kSize);
}

TSUNAGI_TEST(coalesced_writes_mix_with_normal_writes)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::deque<std::string> chunks;
    std::string expected;
    std::string result;
    std::vector<int> order;

    // More writes than one sendmsg can carry, with empty ones and ones that can't fit the socket buffer
    for (int index = 0; index < 300; index++)
    {
        chunks.push_back(random_bytes(index % 3 == 0 ? 100000 : (index % 3 == 1 ? 0 : 5000), index));
        expected += chunks.back();
    }

    for (int index = 0; index < 300; index++)
    {
        WriteMode mode = index % 7 == 0 ? WriteMode::Normal : WriteMode::Coalesced;

        stream.write(chunks[index], [&order, index, size = chunks[index].size()](WriteResult count)
        {
            TSUNAGI_CHECK(count.has_value());
            TSUNAGI_CHECK(*count == size);
            order.push_back(index);
        }, mode);
    }

    std::thread reader([&] { result = read_all(pair.client, expected.size()); });

    loop.run();
    reader.join();

    TSUNAGI_CHECK(result == expected);
    TSUNAGI_CHECK(order.size() == 300);

    for (int index = 0; index < 300; index++)
    {
        TSUNAGI_CHECK(order[index] == index);
    }

    ::close(pair.client);
}

TSUNAGI_TEST(broken_pipe_fails_the_queue_without_signal)
{
    for (WriteMode mode : {WriteMode::Normal, WriteMode::Zctx})
    {
        Loop loop(kSmallLoop);
        auto pair = socket_pair();
        Stream stream(loop, pair.server);
        std::string blob = random_bytes(1 << 20);
        int errors = 0;
        int successes = 0;

        ::close(pair.client);
        ::usleep(10000);

        for (int index = 0; index < 6; index++)
        {
            stream.write(blob, [&](WriteResult count)
            {
                if (count.has_value())
                {
                    successes++;
                }
                else
                {
                    errors++;
                }
            }, mode);
        }

        loop.run();

        TSUNAGI_CHECK(errors + successes == 6);
        TSUNAGI_CHECK(errors > 0);
    }
}

TSUNAGI_TEST(reset_is_delivered_as_error)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::error_code error;

    linger reset{1, 0};
    TSUNAGI_CHECK(::setsockopt(pair.client, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)) == 0);

    stream.on_recv([&](RecvResult chunk)
    {
        TSUNAGI_CHECK(!chunk.has_value());
        error = chunk.error();
    });

    ::close(pair.client);
    loop.run();

    TSUNAGI_CHECK(error.value() == ECONNRESET);
}

TSUNAGI_TEST(single_recv_fires_once)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    int count = 0;

    write_all(pair.client, "abc");

    stream.on_recv([&](RecvResult chunk)
    {
        TSUNAGI_CHECK(chunk.has_value() && chunk->data() == "abc");
        count++;
    }, RecvMode::Single);

    loop.run();

    TSUNAGI_CHECK(count == 1);

    ::close(pair.client);
}

TSUNAGI_TEST(single_recv_can_rearm_from_its_callback)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    int count = 0;

    RecvCallback callback = [&](RecvResult chunk)
    {
        TSUNAGI_CHECK(chunk.has_value());

        if (++count == 1)
        {
            write_all(pair.client, "z");
            stream.on_recv(callback, RecvMode::Single);
        }
    };

    write_all(pair.client, "abc");
    stream.on_recv(callback, RecvMode::Single);

    loop.run();

    TSUNAGI_CHECK(count == 2);

    ::close(pair.client);
}

TSUNAGI_TEST(wrong_calls_fail)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    auto ignore = [](RecvResult) {};

    stream.on_recv(ignore);
    TSUNAGI_CHECK(error_of([&] { stream.on_recv(ignore); }) == EALREADY);

    stream.close();
    TSUNAGI_CHECK(error_of([&] { stream.on_recv(ignore); }) == EBADF);
    TSUNAGI_CHECK(error_of([&] { stream.write("x"); }) == EBADF);

    loop.run();
    ::close(pair.client);
}

TSUNAGI_TEST(hoarded_buffers_park_the_recv)
{
    Loop loop(kTinyRing);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string data = random_bytes(1 << 16, 5);
    std::string result;
    std::vector<Buffer> held;

    auto drain = [&]
    {
        for (const Buffer &buffer : held)
        {
            result += buffer.data();
        }

        held.clear();
    };

    stream.on_recv([&](RecvResult chunk)
    {
        TSUNAGI_CHECK(chunk.has_value());

        if (chunk->empty())
        {
            stream.close();
            return;
        }

        held.push_back(std::move(*chunk));

        if (held.size() == kTinyRing.buffer_count)
        {
            loop.next_tick(drain);
        }
    });

    std::thread writer([&]
    {
        write_all(pair.client, data);
        ::close(pair.client);
    });

    loop.run();
    writer.join();
    drain();

    TSUNAGI_CHECK(result == data);
    TSUNAGI_CHECK(loop.buffers().available() == kTinyRing.buffer_count);
}

TSUNAGI_TEST(parked_stream_can_be_closed)
{
    Loop loop(kTinyRing);
    auto pair = socket_pair();
    std::vector<Buffer> held;

    {
        Stream stream(loop, pair.server);

        write_all(pair.client, random_bytes(1 << 14));

        stream.on_recv([&](RecvResult chunk)
        {
            TSUNAGI_CHECK(chunk.has_value());
            held.push_back(std::move(*chunk));
        });

        loop.run();

        TSUNAGI_CHECK(held.size() == kTinyRing.buffer_count);
    }

    held.clear();
    loop.run();

    TSUNAGI_CHECK(loop.buffers().available() == kTinyRing.buffer_count);

    ::close(pair.client);
}

TSUNAGI_TEST(many_streams_share_a_tiny_ring)
{
    Loop loop({.entries = 256, .buffer_count = 4, .buffer_size = 256});
    std::vector<std::unique_ptr<Stream>> streams;
    std::vector<std::string> received(32);
    int closed = 0;

    for (int index = 0; index < 32; index++)
    {
        auto pair = socket_pair();

        streams.push_back(std::make_unique<Stream>(loop, pair.server));
        write_all(pair.client, random_bytes(8192, index));
        ::close(pair.client);
    }

    for (int index = 0; index < 32; index++)
    {
        streams[index]->on_recv([&, index](RecvResult chunk)
        {
            TSUNAGI_CHECK(chunk.has_value());

            if (chunk->empty())
            {
                closed++;
                streams[index].reset();
                return;
            }

            received[index] += chunk->data();
        });
    }

    loop.run();

    TSUNAGI_CHECK(closed == 32);

    for (int index = 0; index < 32; index++)
    {
        TSUNAGI_CHECK(received[index] == random_bytes(8192, index));
    }

    TSUNAGI_CHECK(loop.buffers().available() == 4);
}

TSUNAGI_TEST(stream_can_die_in_its_recv_callback)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    auto stream = std::make_unique<Stream>(loop, pair.server);

    write_all(pair.client, "x");
    stream->on_recv([&](RecvResult) { stream.reset(); });

    loop.run();

    TSUNAGI_CHECK(stream == nullptr);

    ::close(pair.client);
}

TSUNAGI_TEST(stream_can_die_in_its_write_callback)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    auto stream = std::make_unique<Stream>(loop, pair.server);
    int cancelled = 0;

    stream->write("a", [&](WriteResult) { stream.reset(); });
    stream->write("b", [&](WriteResult count)
    {
        TSUNAGI_CHECK(!count.has_value());
        TSUNAGI_CHECK(count.error().value() == ECANCELED);
        cancelled++;
    });

    loop.run();

    TSUNAGI_CHECK(cancelled == 1);

    ::close(pair.client);
}

TSUNAGI_TEST(close_cancels_writes_after_the_kernel_leaves)
{
    for (WriteMode mode : {WriteMode::Normal, WriteMode::Zctx})
    {
        Loop loop(kSmallLoop);
        auto pair = socket_pair();
        std::string blob = random_bytes(1 << 24);
        int called = 0;

        {
            Stream stream(loop, pair.server);

            stream.on_recv([](RecvResult) { TSUNAGI_CHECK(false); });

            for (int index = 0; index < 3; index++)
            {
                stream.write(blob, [&](WriteResult) { called++; }, mode);
            }

            loop.next_tick([&] { loop.stop(); });
            loop.run();
        }

        loop.run();

        TSUNAGI_CHECK(called == 3);
        TSUNAGI_CHECK(loop.buffers().available() == kSmallLoop.buffer_count);

        ::close(pair.client);
    }
}

// A direct descriptor has no FD for setsockopt, the ring resets it right before it closes it
TSUNAGI_TEST(close_cancels_zero_copy_writes_on_a_direct_descriptor)
{
    LoopOptions options = kSmallLoop;

    options.file_mode = tsunagi::FileMode::Fixed;

    Loop loop(options);
    auto listener = Listener::listen(loop, 0);
    int client = connect_to(port_of(listener.fd()));
    std::string blob = random_bytes(1 << 24);
    std::optional<Stream> stream;
    int called = 0;

    listener.on_accept([&](AcceptResult accepted)
    {
        TSUNAGI_CHECK(accepted.has_value());

        stream.emplace(std::move(*accepted));
        listener.close();
        stream->on_recv([](RecvResult) { TSUNAGI_CHECK(false); });

        for (int index = 0; index < 3; index++)
        {
            stream->write(blob, [&](WriteResult) { called++; }, WriteMode::Zctx);
        }

        loop.next_tick([&]
        {
            stream.reset();
            loop.stop();
        });
    });

    loop.run();
    loop.run();

    TSUNAGI_CHECK(called == 3);
    TSUNAGI_CHECK(loop.buffers().available() == options.buffer_count);

    ::close(client);
}

TSUNAGI_TEST(loop_can_die_with_a_retired_write)
{
    Loop loop(kTinyRing);
    auto pair = socket_pair();
    auto stream = std::make_unique<Stream>(loop, pair.server);
    std::string blob = random_bytes(1 << 24);

    write_all(pair.client, "x");

    stream->on_recv([&](RecvResult chunk)
    {
        TSUNAGI_CHECK(chunk.has_value());

        if (chunk->empty())
        {
            return;
        }

        stream->write(blob, {}, WriteMode::Zctx);
        stream->write(std::move(*chunk));

        loop.next_tick([&]
        {
            stream.reset();
            loop.stop();
        });
    });

    loop.run();

    ::close(pair.client);
}

TSUNAGI_TEST(stream_can_move_while_working)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    std::optional<Stream> moved;
    int count = 0;

    {
        Stream stream(loop, pair.server);

        stream.on_recv([&](RecvResult chunk)
        {
            TSUNAGI_CHECK(chunk.has_value());

            if (chunk->empty())
            {
                moved->close();
            }
            else
            {
                count++;
            }
        });

        moved.emplace(std::move(stream));
    }

    write_all(pair.client, "q");
    ::close(pair.client);

    loop.run();

    TSUNAGI_CHECK(count == 1);
}

TSUNAGI_TEST(shutdown_comes_after_all_writes)
{
    for (WriteMode mode : {WriteMode::Normal, WriteMode::Zctx})
    {
        Loop loop(kSmallLoop);
        auto pair = socket_pair();
        Stream stream(loop, pair.server);
        std::string data = random_bytes(4 << 20, 11);
        std::string result;
        int finished = 0;

        stream.write(data, {}, mode);
        stream.shutdown([&](WriteResult status)
        {
            TSUNAGI_CHECK(status.has_value());
            finished++;
        });

        // The peer reads until the end of the connection, a lost byte or a late end would show here
        std::thread reader([&] { result = read_all(pair.client, data.size() + 1); });

        loop.run();
        reader.join();

        TSUNAGI_CHECK(finished == 1);
        TSUNAGI_CHECK(result == data);

        ::close(pair.client);
    }
}

TSUNAGI_TEST(shutdown_keeps_receiving)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string received;

    stream.on_recv([&](RecvResult chunk)
    {
        TSUNAGI_CHECK(chunk.has_value());
        received += chunk->data();
    });

    stream.shutdown([&](WriteResult status)
    {
        TSUNAGI_CHECK(status.has_value());

        char byte;
        TSUNAGI_CHECK(::read(pair.client, &byte, 1) == 0);

        write_all(pair.client, "still open");
        ::close(pair.client);
    });

    loop.run();

    TSUNAGI_CHECK(received == "still open");
}

TSUNAGI_TEST(write_after_shutdown_fails)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    int errors = 0;

    stream.shutdown();
    stream.write("late", [&](WriteResult count)
    {
        TSUNAGI_CHECK(!count.has_value());
        TSUNAGI_CHECK(count.error().value() == EPIPE);
        errors++;
    });

    loop.run();

    TSUNAGI_CHECK(errors == 1);

    ::close(pair.client);
}

TSUNAGI_TEST(stream_can_close_in_shutdown_callback)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    auto stream = std::make_unique<Stream>(loop, pair.server);

    stream->on_recv([](RecvResult) { TSUNAGI_CHECK(false); });
    stream->shutdown([&](WriteResult) { stream.reset(); });

    loop.run();

    TSUNAGI_CHECK(stream == nullptr);

    ::close(pair.client);
}

TSUNAGI_TEST(pending_bytes_follow_the_queue)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string blob = random_bytes(1 << 20);
    std::string result;

    TSUNAGI_CHECK(stream.pending_bytes() == 0);

    stream.write(blob);
    stream.write(blob);

    TSUNAGI_CHECK(stream.pending_bytes() == blob.size() * 2);

    std::thread reader([&] { result = read_all(pair.client, blob.size() * 2); });

    loop.run();
    reader.join();

    TSUNAGI_CHECK(stream.pending_bytes() == 0);

    ::close(pair.client);
}

TSUNAGI_TEST(full_queue_drains_once_at_low_limit)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string blob = random_bytes(1 << 20);
    int drains = 0;

    stream.set_write_limits(3 << 20, 1 << 20);

    stream.on_drain([&]
    {
        drains++;

        TSUNAGI_CHECK(stream.writable());
        TSUNAGI_CHECK(stream.pending_bytes() <= (1 << 20));
    });

    for (int index = 0; index < 3; index++)
    {
        stream.write(blob);
        TSUNAGI_CHECK(stream.writable());
    }

    stream.write(blob);
    TSUNAGI_CHECK(!stream.writable());

    stream.write(blob);

    std::thread reader([&] { read_all(pair.client, blob.size() * 5); });

    loop.run();
    reader.join();

    TSUNAGI_CHECK(drains == 1);

    ::close(pair.client);
}

TSUNAGI_TEST(failed_queue_is_not_counted)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string blob = random_bytes(1 << 20);

    ::close(pair.client);
    ::usleep(10000);

    stream.set_write_limits(1 << 20, 1 << 19);
    stream.write(blob);
    stream.write(blob);

    TSUNAGI_CHECK(!stream.writable());

    loop.run();

    TSUNAGI_CHECK(stream.pending_bytes() == 0);
    TSUNAGI_CHECK(stream.writable());
}

TSUNAGI_TEST(zero_copy_falls_back_when_locked_memory_runs_out)
{
    Loop loop(kBigLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string data = random_bytes(4 << 20, 13);
    std::string result;
    int finished = 0;

    rlimit old_limit;
    TSUNAGI_CHECK(::getrlimit(RLIMIT_MEMLOCK, &old_limit) == 0);

    // The ring is already created, only the pages of the send are over this limit
    rlimit limit = old_limit;
    limit.rlim_cur = 1024;
    TSUNAGI_CHECK(::setrlimit(RLIMIT_MEMLOCK, &limit) == 0);

    stream.write(data, [&](WriteResult count)
    {
        TSUNAGI_CHECK(count.has_value() && *count == data.size());
        finished++;
    }, WriteMode::Zctx);

    std::thread reader([&] { result = read_all(pair.client, data.size()); });

    loop.run();
    reader.join();

    TSUNAGI_CHECK(::setrlimit(RLIMIT_MEMLOCK, &old_limit) == 0);
    TSUNAGI_CHECK(finished == 1);
    TSUNAGI_CHECK(result == data);

    ::close(pair.client);
}


TSUNAGI_TEST(paused_recv_leaves_bytes_in_the_kernel)
{
    Loop loop(kBigLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    tsunagi::Timer timer(loop);
    std::string data = random_bytes(8 << 20, 7);
    std::string result;
    std::size_t at_pause = 0;
    bool resumed = false;

    stream.on_recv([&](RecvResult chunk)
    {
        TSUNAGI_CHECK(chunk.has_value());

        if (chunk->empty())
        {
            stream.close();
            return;
        }

        // A result that was on its way when the pause came still arrives, nothing more until the resume
        TSUNAGI_CHECK(resumed || !stream.recv_paused() || result.size() <= at_pause + (kBigLoop.buffer_count * kBigLoop.buffer_size));
        result += chunk->data();

        if (at_pause == 0 && result.size() >= (1 << 16))
        {
            stream.pause_recv();
            at_pause = result.size();

            // The writer fills the socket and waits, then the stream takes the rest
            timer.after(std::chrono::milliseconds(200), [&]
            {
                TSUNAGI_CHECK(stream.recv_paused());
                TSUNAGI_CHECK(result.size() < data.size());
                resumed = true;
                stream.resume_recv();
            });
        }
    });

    std::thread writer([&]
    {
        write_all(pair.client, data);
        ::close(pair.client);
    });

    loop.run();
    writer.join();

    TSUNAGI_CHECK(resumed);
    TSUNAGI_CHECK(result == data);
    TSUNAGI_CHECK(loop.buffers().available() == kBigLoop.buffer_count);
}

TSUNAGI_TEST(resume_before_the_cancel_lands_loses_nothing)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string data = random_bytes(1 << 18, 9);
    std::string result;
    int errors = 0;

    stream.on_recv([&](RecvResult chunk)
    {
        if (!chunk.has_value())
        {
            errors++;
            return;
        }

        if (chunk->empty())
        {
            stream.close();
            return;
        }

        result += chunk->data();

        // Every chunk pauses and resumes at once, the cancel of the kernel comes after
        stream.pause_recv();
        stream.resume_recv();
    });

    std::thread writer([&]
    {
        write_all(pair.client, data);
        ::close(pair.client);
    });

    loop.run();
    writer.join();

    TSUNAGI_CHECK(errors == 0);
    TSUNAGI_CHECK(result == data);
    TSUNAGI_CHECK(loop.buffers().available() == kSmallLoop.buffer_count);
}

TSUNAGI_TEST(parked_recv_can_pause_and_resume)
{
    Loop loop(kTinyRing);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string data = random_bytes(1 << 15, 11);
    std::string result;
    std::vector<Buffer> held;

    stream.on_recv([&](RecvResult chunk)
    {
        TSUNAGI_CHECK(chunk.has_value());

        if (chunk->empty())
        {
            stream.close();
            return;
        }

        held.push_back(std::move(*chunk));

        // The ring runs dry and the recv parks, a pause takes it out of the line of waiters
        if (held.size() == kTinyRing.buffer_count)
        {
            loop.next_tick([&]
            {
                stream.pause_recv();

                for (const Buffer &buffer : held)
                {
                    result += buffer.data();
                }

                held.clear();
                TSUNAGI_CHECK(stream.recv_paused());
                stream.resume_recv();
            });
        }
    });

    std::thread writer([&]
    {
        write_all(pair.client, data);
        ::close(pair.client);
    });

    loop.run();
    writer.join();

    for (const Buffer &buffer : held)
    {
        result += buffer.data();
    }

    held.clear();

    TSUNAGI_CHECK(result == data);
    TSUNAGI_CHECK(loop.buffers().available() == kTinyRing.buffer_count);
}

TSUNAGI_TEST(paused_stream_can_be_closed)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();

    {
        Stream stream(loop, pair.server);

        stream.on_recv([&](RecvResult chunk)
        {
            TSUNAGI_CHECK(chunk.has_value());
            stream.pause_recv();
        });

        // The loop ends when nothing is in the kernel anymore, the paused recv isn't
        write_all(pair.client, random_bytes(1 << 12));
        loop.run();
        TSUNAGI_CHECK(stream.recv_paused());
    }

    loop.run();

    TSUNAGI_CHECK(loop.buffers().available() == kSmallLoop.buffer_count);

    ::close(pair.client);
}
