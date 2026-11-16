#pragma once

#include "tsunagi/core/options.hpp"
#include "tsunagi/core/page_memory.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace tsunagi
{
    namespace detail
    {
        class WritePool;
    } // namespace detail

    // Memory to build outgoing data in, the data is sent from here so it is never copied
    // It belongs to the thread of its loop and it must die before the loop
    class WriteBuffer
    {
    public:
        // Empty buffer
        WriteBuffer();

        WriteBuffer(detail::WritePool *pool, char *data, std::size_t capacity, int size_class);

        // Destructor
        ~WriteBuffer();

        // Buffer owns its memory, so it can be moved but not copied
        WriteBuffer(const WriteBuffer &) = delete;
        WriteBuffer &operator=(const WriteBuffer &) = delete;
        WriteBuffer(WriteBuffer &&other) noexcept;
        WriteBuffer &operator=(WriteBuffer &&other) noexcept;

        // Add bytes to the end, returns false and adds nothing if they don't fit
        bool append(std::string_view data);

        // Get the memory to fill it directly, resize() tells how much of it is used
        char *data();

        // Set the used size, returns false if it is above the capacity
        bool resize(std::size_t size);

        // Forget the bytes and keep the memory
        void clear();

        // Get the bytes
        std::string_view view() const;

        std::size_t size() const;
        std::size_t capacity() const;

        // Is the memory from the pool, otherwise it is from the heap
        bool pooled() const;

    private:
        // Give the memory back
        void reset();

        detail::WritePool *pool_;
        char *data_;
        std::size_t size_;
        std::size_t capacity_;
        int size_class_; // Negative means that the memory is from the heap
    };

    // Counters of a loop, they show if the pool is too small for the traffic
    struct WriteStats
    {
        uint64_t pool_allocations = 0;
        uint64_t overflow_allocations = 0;
        uint64_t failed_allocations = 0;
        std::size_t overflow_bytes = 0; // Heap memory that is in use now
    };

    namespace detail
    {
        // Slots of a few sizes in one mmap region, the heap takes over up to a limit when they run out
        class WritePool
        {
        public:
            // Constructor, throws std::system_error on failure
            explicit WritePool(const LoopOptions &options);

            // Get memory for at least size bytes, it is empty if the slots and the overflow limit are full
            std::optional<WriteBuffer> allocate(std::size_t size);

            // Take back the memory of a buffer
            void release(char *data, std::size_t capacity, int size_class);

            // Get the region for registering
            char *data() const;
            std::size_t size() const;

            // Is this data in the region
            bool contains(std::string_view data) const;

            const WriteStats &stats() const;

        private:
            struct SizeClass
            {
                std::size_t slot_size;
                std::vector<char *> free; // Last freed is first used, its memory is still in the CPU cache
            };

            PageMemory memory_;
            std::vector<SizeClass> classes_;
            std::size_t overflow_limit_;
            WriteStats stats_;
        };
    } // namespace detail
} // namespace tsunagi
