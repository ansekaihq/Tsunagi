#include "tsunagi/core/timer.hpp"

#include <cerrno>
#include <utility>

/**
 * Usings
 */
using Timer = tsunagi::Timer;
using TimerCallback = tsunagi::TimerCallback;
using TimerMode = tsunagi::TimerMode;
using TimerOperation = tsunagi::detail::TimerOperation;
using Clock = std::chrono::steady_clock;

namespace
{
    // Delivers the time to a callback
    class CallbackTimer : public TimerOperation
    {
    public:
        CallbackTimer(tsunagi::Loop &loop, std::chrono::nanoseconds first, std::chrono::nanoseconds period, TimerMode mode, TimerCallback callback)
            : TimerOperation(loop, first, period, mode), callback_(std::move(callback))
        {
        }

    protected:
        void deliver() override
        {
            if (armed())
            {
                callback_();
                return;
            }

            // Timer can destroy this object from the callback, so it can't run from the member
            auto callback = std::move(callback_);
            callback();
        }

    private:
        TimerCallback callback_;
    };
} // namespace

TimerOperation::TimerOperation(Loop &loop, std::chrono::nanoseconds first, std::chrono::nanoseconds period, TimerMode mode)
    : Operation(loop, -1), next_(Clock::now() + first), period_(period), mode_(mode), time_{}
{
}

/**
 * Fill the SQE
 */
void TimerOperation::prepare(io_uring_sqe *sqe)
{
    // Steady clock is CLOCK_MONOTONIC, the clock of absolute timeouts
    auto since_boot = std::chrono::duration_cast<std::chrono::nanoseconds>(next_.time_since_epoch());

    time_.tv_sec = since_boot.count() / 1000000000;
    time_.tv_nsec = since_boot.count() % 1000000000;

    io_uring_prep_timeout(sqe, &time_, 0, IORING_TIMEOUT_ABS);
}

/**
 * Decode the CQE
 */
void TimerOperation::finish(int, uint32_t)
{
    if (period_.count() > 0)
    {
        next_ += period_;

        auto now = Clock::now();
        if (mode_ == TimerMode::Skip && next_ <= now)
        {
            next_ = now + period_;
        }

        arm();
    }

    deliver();
}

/**
 * A stopped timer has nothing to free
 */
void TimerOperation::discard(int, uint32_t)
{
}

Timer::Timer(Loop &loop) : loop_(&loop)
{
}

Timer::~Timer()
{
    stop();
}

/**
 * Move
 */
Timer &Timer::operator=(Timer &&other) noexcept
{
    if (this != &other)
    {
        stop();
        loop_ = other.loop_;
        operation_ = std::move(other.operation_);
    }

    return *this;
}

/**
 * Run the function once
 */
void Timer::after(std::chrono::nanoseconds delay, TimerCallback callback)
{
    stop();

    operation_ = std::make_unique<CallbackTimer>(*loop_, delay, std::chrono::nanoseconds(0), TimerMode::Skip, std::move(callback));
    operation_->arm();
}

/**
 * Run the function after every period
 */
void Timer::every(std::chrono::nanoseconds period, TimerCallback callback, TimerMode mode)
{
    stop();

    operation_ = std::make_unique<CallbackTimer>(*loop_, period, period, mode, std::move(callback));
    operation_->arm();
}

/**
 * Stop the timer
 */
void Timer::stop()
{
    detail::Operation::stop(std::move(operation_));
    operation_.reset();
}

/**
 * Is the timer going to run
 */
bool Timer::active() const
{
    return operation_ && operation_->armed();
}
