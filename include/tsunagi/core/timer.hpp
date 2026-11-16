#pragma once

#include "tsunagi/core/loop.hpp"
#include "tsunagi/core/operation.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>

namespace tsunagi
{
    enum class TimerMode
    {
        Skip,   // A late timer drops the runs it missed and continues from now
        CatchUp // A late timer runs the missed ones one after another
    };

    using TimerCallback = std::function<void()>;

    namespace detail
    {
        // Sleeps until an absolute time, so the delay of a run doesn't move the next one
        class TimerOperation : public Operation
        {
        public:
            TimerOperation(Loop &loop, std::chrono::nanoseconds first, std::chrono::nanoseconds period, TimerMode mode);

        protected:
            // Called when the time comes, this object can be destroyed during the call if armed() is false
            virtual void deliver() = 0;

            void prepare(io_uring_sqe *sqe) override;
            void finish(int res, uint32_t flags) override;
            void discard(int res, uint32_t flags) override;

        private:
            std::chrono::steady_clock::time_point next_;
            std::chrono::nanoseconds period_; // Zero means that it runs once
            TimerMode mode_;
            __kernel_timespec time_;
        };
    } // namespace detail

    // Runs a function on the thread of the loop, runs of a timer never overlap
    // An active timer keeps run() alive, destroying the timer stops it
    class Timer
    {
    public:
        explicit Timer(Loop &loop);

        // Destructor, stops the timer
        ~Timer();

        // Move
        Timer(Timer &&other) noexcept = default;
        Timer &operator=(Timer &&other) noexcept;

        // Run the function once after the delay, replaces what the timer was doing
        void after(std::chrono::nanoseconds delay, TimerCallback callback);

        // Run the function after every period, replaces what the timer was doing
        void every(std::chrono::nanoseconds period, TimerCallback callback, TimerMode mode = TimerMode::Skip);

        // Stop the timer, safe to call more than once
        void stop();

        // Is the timer going to run
        bool active() const;

    private:
        Loop *loop_;
        std::unique_ptr<detail::TimerOperation> operation_;
    };
} // namespace tsunagi
