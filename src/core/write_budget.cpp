#include "tsunagi/core/write_budget.hpp"

#include <utility>

/**
 * Usings
 */
using WriteBudget = tsunagi::detail::WriteBudget;
using DrainCallback = tsunagi::DrainCallback;

/**
 * Set the limits
 */
void WriteBudget::set_limits(std::size_t high, std::size_t low)
{
    high_ = high;
    low_ = low;
}

/**
 * Keep the function for the next drain
 */
void WriteBudget::on_drain(DrainCallback callback)
{
    drain_ = std::move(callback);
}

/**
 * Count new bytes
 */
void WriteBudget::add(std::size_t bytes)
{
    pending_ += bytes;

    if (pending_ > high_)
    {
        full_ = true;
    }
}

/**
 * Stop counting bytes
 */
DrainCallback WriteBudget::remove(std::size_t bytes)
{
    pending_ -= bytes;

    if (full_ && pending_ <= low_)
    {
        full_ = false;
        return drain_;
    }

    return {};
}

/**
 * Forget everything
 */
void WriteBudget::clear()
{
    pending_ = 0;
    full_ = false;
}

/**
 * Getters
 */
std::size_t WriteBudget::pending() const { return pending_; }
bool WriteBudget::writable() const { return !full_; }
