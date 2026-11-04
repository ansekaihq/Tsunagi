#pragma once

#include "core/buffer.hpp"

#include <liburing.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <unordered_map>

namespace kagune
{
    // Default SQ size of a loop
    inline constexpr unsigned kDefaultEntries = 4096;

    namespace detail
    {
        // Base of everything that waits for a CQE, its address is the user_data of the SQE
        class Completion
        {
        public:
            virtual ~Completion() = default;

            // Called for every CQE, multi shot operations are called more than once
            virtual void complete(int res, uint32_t flags) = 0;
        };
    } // namespace detail

    // A loop belongs to the thread that created it, it can not be used from other threads
    class Loop
    {
    public:
        // Constructor, throws std::system_error on failure
        explicit Loop(unsigned entries = kDefaultEntries, unsigned buffer_count = kDefaultBufferCount, unsigned buffer_size = kDefaultBufferSize, HugePageMode huge_page_mode = HugePageMode::Auto);

        // Destructor
        ~Loop();

        // Kernel keeps the ring and completions point to the loop, so it can't be copied or moved
        Loop(const Loop &) = delete;
        Loop &operator=(const Loop &) = delete;

        // Run until stop() is called or there is no work left
        void run();

        // Stop the run() after the current iteration
        void stop();

        // Run the function on the next iteration
        void next_tick(std::function<void()> fn);

        // Get the provided buffers of this loop
        detail::BufferRing &buffers();

        // Get an SQE that reports to completion, submits the queue when it is full
        io_uring_sqe *get_sqe(detail::Completion *completion);

        // Cancel an operation, it still gets a final CQE
        void cancel(detail::Completion *completion);

        // Keep a completion alive until release() or the end of the loop, for owners that can't wait for its last CQE
        void retire(std::unique_ptr<detail::Completion> completion);

        // Free a retired completion
        void release(detail::Completion *completion);

        // Submit the queue and dispatch completions, blocks only if there is nothing else to do
        void wait();

    private:
        // Target of cancel SQEs, their result does not matter
        class Canceller : public detail::Completion
        {
        public:
            void complete(int res, uint32_t flags) override;
        };

        // Run the ticks that are queued before this call
        void run_ticks();

        // Dispatch ready CQEs
        void reap();

        io_uring ring_;
        bool running_;
        bool stopping_; // stop() is called and run() must not block anymore
        std::size_t pending_; // Operations that will produce at least one more CQE
        std::deque<std::function<void()>> next_ticks_;
        std::unordered_map<detail::Completion *, std::unique_ptr<detail::Completion>> retired_;
        Canceller canceller_;
        std::unique_ptr<detail::BufferRing> buffers_;
    };
} // namespace kagune
