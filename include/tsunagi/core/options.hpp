#pragma once

#include <cstddef>

namespace tsunagi
{
    // Default provided buffers of a loop, count must be a power of two
    inline constexpr unsigned kDefaultBufferCount = 256;
    inline constexpr unsigned kDefaultBufferSize = 4 * 1024;

    // Sizes of the slots of the write pool
    inline constexpr std::size_t kWriteSmallSize = 4 * 1024;
    inline constexpr std::size_t kWriteMediumSize = 64 * 1024;
    inline constexpr std::size_t kWriteLargeSize = 1024 * 1024;

    // Default slots of the write pool
    inline constexpr unsigned kDefaultWriteSmallCount = 256;
    inline constexpr unsigned kDefaultWriteMediumCount = 32;
    inline constexpr unsigned kDefaultWriteLargeCount = 4;

    // Default limit of the heap memory that write buffers can use when the pool is full
    inline constexpr std::size_t kDefaultWriteOverflowLimit = 64 * 1024 * 1024;

    enum class HugePageMode
    {
        Auto,    // Reserved huge pages if the pool has them, otherwise transparent huge pages
        Hugetlb, // Only reserved huge pages, fails if the pool is empty
        Off      // Normal pages
    };

    enum class BufferMode
    {
        Fixed,      // Every recv takes a whole buffer
        Incremental // Recvs share a buffer until it is full, small messages don't waste memory
    };

    // Default SQ size of a loop
    inline constexpr unsigned kDefaultEntries = 4096;

    // Default size of the table of direct descriptors
    inline constexpr unsigned kDefaultFixedFiles = 65536;

    // Default time that NAPI polls the NIC before it sleeps
    inline constexpr unsigned kDefaultBusyPollUs = 50;

    enum class FileMode
    {
        Normal, // Streams use normal file descriptors
        Fixed   // Streams live in a table of the ring, fd() is an index for the ring and not a real FD
    };

    enum class SubmitMode
    {
        Normal, // run() submits with a system call
        Sqpoll  // A kernel thread reads the SQ, system calls go away but it uses a CPU
    };

    enum class NapiMode
    {
        Off,
        BusyPoll // Poll the NIC while waiting, latency gets lower but it uses a CPU
    };

    struct LoopOptions
    {
        unsigned entries = kDefaultEntries;
        unsigned buffer_count = kDefaultBufferCount;
        unsigned buffer_size = kDefaultBufferSize;
        unsigned fixed_files = kDefaultFixedFiles;
        unsigned busy_poll_us = kDefaultBusyPollUs;
        unsigned write_small_count = kDefaultWriteSmallCount;
        unsigned write_medium_count = kDefaultWriteMediumCount;
        unsigned write_large_count = kDefaultWriteLargeCount;
        std::size_t write_overflow_limit = kDefaultWriteOverflowLimit;
        int cpu = -1; // CPU to pin the thread of the loop, -1 leaves it free
        bool registered_buffers = false; // Needed for WriteMode::ZctxFixed, both pools count against ulimit -l
        HugePageMode huge_page_mode = HugePageMode::Auto;
        BufferMode buffer_mode = BufferMode::Fixed;
        FileMode file_mode = FileMode::Normal;
        SubmitMode submit_mode = SubmitMode::Normal;
        NapiMode napi_mode = NapiMode::Off;
    };
} // namespace tsunagi
