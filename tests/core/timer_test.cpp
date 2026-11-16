#include "tsunagi/tsunagi.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

#include <unistd.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

using namespace std::chrono_literals;

using tsunagi::Loop;
using tsunagi::LoopOptions;
using tsunagi::Timer;
using tsunagi::TimerMode;
using Clock = std::chrono::steady_clock;

namespace
{
    constexpr LoopOptions kSmallLoop{.entries = 64, .buffer_count = 16, .buffer_size = 2048};

    double milliseconds_since(Clock::time_point start)
    {
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }
} // namespace

TSUNAGI_TEST(after_runs_once_on_time)
{
    Loop loop(kSmallLoop);
    Timer timer(loop);
    auto start = Clock::now();
    int runs = 0;
    double elapsed = 0;

    timer.after(30ms, [&]
    {
        runs++;
        elapsed = milliseconds_since(start);
    });

    TSUNAGI_CHECK(timer.active());

    loop.run();

    TSUNAGI_CHECK(runs == 1);
    TSUNAGI_CHECK(elapsed >= 30);
    TSUNAGI_CHECK(!timer.active());
}

TSUNAGI_TEST(every_keeps_its_period)
{
    Loop loop(kSmallLoop);
    Timer timer(loop);
    auto start = Clock::now();
    int runs = 0;

    timer.every(10ms, [&]
    {
        if (++runs == 20)
        {
            timer.stop();
        }
    });

    loop.run();

    double elapsed = milliseconds_since(start);

    // Times are absolute, so small delays of runs don't add up
    TSUNAGI_CHECK(runs == 20);
    TSUNAGI_CHECK(elapsed >= 200);
    TSUNAGI_CHECK(elapsed < 260);
}

TSUNAGI_TEST(skip_mode_drops_missed_runs)
{
    Loop loop(kSmallLoop);
    Timer timer(loop);
    int runs = 0;

    timer.every(10ms, [&]
    {
        if (++runs == 1)
        {
            ::usleep(55000);
        }
        else if (runs == 3)
        {
            timer.stop();
        }
    });

    auto start = Clock::now();
    loop.run();

    // The next run was already armed and comes late, the third one is a full period after it
    TSUNAGI_CHECK(runs == 3);
    TSUNAGI_CHECK(milliseconds_since(start) >= 70);
}

TSUNAGI_TEST(catch_up_mode_runs_missed_ones)
{
    Loop loop(kSmallLoop);
    Timer timer(loop);
    int runs = 0;

    timer.every(10ms, [&]
    {
        if (++runs == 1)
        {
            ::usleep(55000);
        }

        if (runs == 6)
        {
            timer.stop();
        }
    }, TimerMode::CatchUp);

    auto start = Clock::now();
    loop.run();

    TSUNAGI_CHECK(runs == 6);
    TSUNAGI_CHECK(milliseconds_since(start) < 95);
}

TSUNAGI_TEST(runs_never_overlap)
{
    Loop loop(kSmallLoop);
    Timer timer(loop);
    bool inside = false;
    int runs = 0;

    timer.every(1ms, [&]
    {
        TSUNAGI_CHECK(!inside);

        inside = true;
        ::usleep(3000);
        inside = false;

        if (++runs == 5)
        {
            timer.stop();
        }
    });

    loop.run();

    TSUNAGI_CHECK(runs == 5);
}

TSUNAGI_TEST(stop_keeps_it_from_running)
{
    Loop loop(kSmallLoop);
    Timer timer(loop);

    timer.after(10ms, [] { TSUNAGI_CHECK(false); });
    timer.stop();
    timer.stop();

    TSUNAGI_CHECK(!timer.active());

    loop.run();
}

TSUNAGI_TEST(destroyed_timer_does_not_run)
{
    Loop loop(kSmallLoop);

    {
        Timer timer(loop);
        timer.every(1ms, [] { TSUNAGI_CHECK(false); });
    }

    loop.run();
}

TSUNAGI_TEST(loop_can_die_with_a_stopped_timer)
{
    Loop loop(kSmallLoop);
    Timer timer(loop);

    timer.every(1ms, [] { TSUNAGI_CHECK(false); });
    timer.stop();
}

TSUNAGI_TEST(calling_again_replaces_the_timer)
{
    Loop loop(kSmallLoop);
    Timer timer(loop);
    int runs = 0;

    timer.after(5ms, [] { TSUNAGI_CHECK(false); });
    timer.after(10ms, [&] { runs++; });

    loop.run();

    TSUNAGI_CHECK(runs == 1);
}

TSUNAGI_TEST(after_can_arm_itself_from_its_callback)
{
    Loop loop(kSmallLoop);
    Timer timer(loop);
    int runs = 0;

    std::function<void()> callback = [&]
    {
        if (++runs < 5)
        {
            timer.after(1ms, callback);
        }
    };

    timer.after(1ms, callback);
    loop.run();

    TSUNAGI_CHECK(runs == 5);
}

TSUNAGI_TEST(timer_can_die_in_its_callback)
{
    Loop loop(kSmallLoop);

    auto once = std::make_unique<Timer>(loop);
    auto repeating = std::make_unique<Timer>(loop);

    once->after(1ms, [&] { once.reset(); });
    repeating->every(1ms, [&] { repeating.reset(); });

    loop.run();

    TSUNAGI_CHECK(once == nullptr);
    TSUNAGI_CHECK(repeating == nullptr);
}

TSUNAGI_TEST(timer_can_move_while_active)
{
    Loop loop(kSmallLoop);
    Timer timer(loop);
    int runs = 0;

    timer.after(5ms, [&] { runs++; });

    Timer moved = std::move(timer);

    TSUNAGI_CHECK(moved.active());
    TSUNAGI_CHECK(!timer.active());

    loop.run();

    TSUNAGI_CHECK(runs == 1);
}

TSUNAGI_TEST(many_timers_run_in_time_order)
{
    Loop loop(kSmallLoop);
    std::vector<Timer> timers;
    std::vector<int> order;

    timers.reserve(5);

    for (int index = 4; index >= 0; index--)
    {
        timers.emplace_back(loop);
        timers.back().after((index + 1) * 5ms, [&, index] { order.push_back(index); });
    }

    loop.run();

    TSUNAGI_CHECK((order == std::vector<int>{0, 1, 2, 3, 4}));
}

TSUNAGI_TEST(timer_works_with_sqpoll)
{
    Loop loop({.entries = 64, .buffer_count = 16, .buffer_size = 2048, .submit_mode = tsunagi::SubmitMode::Sqpoll});
    Timer timer(loop);
    int runs = 0;

    timer.every(2ms, [&]
    {
        if (++runs == 5)
        {
            timer.stop();
        }
    });

    loop.run();

    TSUNAGI_CHECK(runs == 5);
}
