#pragma once

#include <cstddef>
#include <functional>

namespace tsunagi
{
    // Default limits of queued bytes, a socket is not writable above the high limit until it drops to the low limit
    inline constexpr std::size_t kDefaultHighWater = 1024 * 1024;
    inline constexpr std::size_t kDefaultLowWater = 256 * 1024;

    using DrainCallback = std::function<void()>;

    namespace detail
    {
        // Counts the bytes that wait to be sent, so a user can slow down for a slow peer
        class WriteBudget
        {
        public:
            // Set the limits
            void set_limits(std::size_t high, std::size_t low);

            // Call the function once when the queue drops to the low limit after it went above the high limit
            void on_drain(DrainCallback callback);

            // Count new bytes
            void add(std::size_t bytes);

            // Stop counting bytes, returns the function to call when the queue drained
            DrainCallback remove(std::size_t bytes);

            // Forget everything, the queue is gone
            void clear();

            // Get count of queued bytes
            std::size_t pending() const;

            // Is the queue below the limits
            bool writable() const;

        private:
            std::size_t pending_ = 0;
            std::size_t high_ = kDefaultHighWater;
            std::size_t low_ = kDefaultLowWater;
            bool full_ = false;
            DrainCallback drain_;
        };
    } // namespace detail
} // namespace tsunagi
