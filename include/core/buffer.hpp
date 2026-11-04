#pragma once

#include <liburing.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string_view>

namespace kagune
{
    // Default provided buffers of a loop, count must be a power of two
    inline constexpr unsigned kDefaultBufferCount = 1024;
    inline constexpr unsigned kDefaultBufferSize = 16 * 1024;

    enum class HugePageMode
    {
        Auto,    // Reserved huge pages if the pool has them, otherwise transparent huge pages
        Hugetlb, // Only reserved huge pages, fails if the pool is empty
        Off      // Normal pages
    };

    namespace detail
    {
        class BufferRing;
    } // namespace detail

    // Received bytes, the memory goes back to the loop when this object is destroyed
    class Buffer
    {
    public:
        // Empty buffer
        Buffer();

        Buffer(detail::BufferRing *ring, uint16_t id, std::size_t size, std::size_t offset = 0);

        // Destructor
        ~Buffer();

        // Buffer owns its memory, so it can be moved but not copied
        Buffer(const Buffer &) = delete;
        Buffer &operator=(const Buffer &) = delete;
        Buffer(Buffer &&other) noexcept;
        Buffer &operator=(Buffer &&other) noexcept;

        // Get the bytes, valid until this object is destroyed
        std::string_view data() const;

        std::size_t size() const;
        bool empty() const;

    private:
        // Give the memory back
        void reset();

        detail::BufferRing *ring_;
        uint16_t id_;
        std::size_t size_;
        std::size_t offset_; // Where the bytes start in the memory
    };

    namespace detail
    {
        // Operation that stopped because the ring was empty
        class BufferWaiter
        {
        public:
            virtual ~BufferWaiter() = default;

            // Called when a buffer is free again
            virtual void resume() = 0;
        };

        // Buffers that the kernel picks from when data arrives
        class BufferRing
        {
        public:
            // Constructor, throws std::system_error on failure
            BufferRing(io_uring &ring, unsigned count, unsigned buffer_size, HugePageMode mode);

            // Destructor
            ~BufferRing();

            // Kernel keeps the address of this ring, so it can't be copied or moved
            BufferRing(const BufferRing &) = delete;
            BufferRing &operator=(const BufferRing &) = delete;

            // Get the group id for SQEs
            uint16_t group() const;

            // Get size of a single buffer
            unsigned buffer_size() const;

            // Is the memory on reserved huge pages, otherwise it asks for transparent huge pages
            bool huge_pages() const;

            // Get count of buffers that are not with the user, the kernel may have used some of them already
            unsigned available() const;

            // Take the buffer that a CQE reports
            Buffer take(uint16_t id, std::size_t size, std::size_t offset = 0);

            // Get the memory of a buffer
            char *address(uint16_t id) const;

            // Give a buffer back to the kernel
            void recycle(uint16_t id);

            // Add or remove an operation that waits for a free buffer
            void park(BufferWaiter *waiter);
            void unpark(BufferWaiter *waiter);

        private:
            io_uring &ring_;
            io_uring_buf_ring *buf_ring_;
            char *memory_;
            std::size_t memory_size_;
            bool huge_pages_;
            unsigned count_;
            unsigned buffer_size_;
            unsigned available_;
            std::deque<BufferWaiter *> waiters_;
        };
    } // namespace detail
} // namespace kagune
