#pragma once

#include "tsunagi/core/completion.hpp"
#include "tsunagi/core/options.hpp"
#include "tsunagi/core/write_pool.hpp"

#include <liburing.h>

#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tsunagi
{
    namespace detail
    {
        class BufferRing;
    } // namespace detail

    // A loop belongs to the thread that created it, it can not be used from other threads
    class Loop
    {
    public:
        // Constructor, throws std::system_error on failure
        explicit Loop(const LoopOptions &options = {});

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

        // Run the function on the thread of the loop, this is the only call that is safe from other threads
        // It wakes a sleeping loop but it doesn't keep run() alive
        void post(std::function<void()> fn);

        // Get the options of this loop
        const LoopOptions &options() const;

        // Get the provided buffers of this loop
        detail::BufferRing &buffers();

        // Get memory to build outgoing data in, it comes from the pool or from the heap up to the overflow limit
        // It is empty when both are full, this usually means that peers are too slow
        std::optional<WriteBuffer> allocate(std::size_t size);

        // Get the counters of allocate()
        const WriteStats &write_stats() const;

        // Get the index of the registered region of this data, -1 means that it is not registered
        int fixed_index(std::string_view data) const;

        // Get an SQE that reports to completion, submits the queue when it is full
        io_uring_sqe *get_sqe(detail::Completion *completion);

        // Cancel an operation, it still gets a final CQE
        void cancel(detail::Completion *completion);

        // Close a direct descriptor, reset drops what the socket still holds instead of sending it
        void close_fixed(int index, bool reset = false);

        // Close an FD through the ring, after the operations queued before it: closed at once, the number could go to a new socket
        // while an operation that names it still waits to be submitted, and that operation would reach the new socket
        void close_fd(int fd);

        // Keep a completion alive until release() or the end of the loop, for owners that can't wait for its last CQE
        void retire(std::unique_ptr<detail::Completion> completion);

        // Free a retired completion
        void release(detail::Completion *completion);

        // Submit the queue and dispatch completions, blocks only if there is nothing else to do
        void wait();

    private:
        // Reads the eventfd that post() writes to
        class Waker : public detail::Completion
        {
        public:
            explicit Waker(Loop &loop);

            // Wait for the next post
            void arm();

            void complete(int res, uint32_t flags) override;

        private:
            Loop &loop_;
            uint64_t value_;
        };

        // Target of SQEs that nobody waits for
        class Ignorer : public detail::Completion
        {
        public:
            void complete(int res, uint32_t flags) override;
        };

        // Is something other than the waker in the kernel
        bool has_work() const;

        // Run the ticks that are queued before this call
        void run_ticks();

        // Dispatch ready CQEs
        void reap();

        LoopOptions options_;
        io_uring ring_;
        bool running_;
        bool stopping_; // stop() is called and run() must not block anymore
        std::size_t pending_; // Operations that will produce at least one more CQE
        std::deque<std::function<void()>> next_ticks_;
        std::unordered_map<detail::Completion *, std::unique_ptr<detail::Completion>> retired_;
        Ignorer ignorer_;
        std::unique_ptr<detail::BufferRing> buffers_;
        std::unique_ptr<detail::WritePool> write_pool_;
        int wake_fd_;
        std::mutex posted_mutex_;
        std::vector<std::function<void()>> posted_;
        Waker waker_;
    };
} // namespace tsunagi
