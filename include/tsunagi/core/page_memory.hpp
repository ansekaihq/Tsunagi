#pragma once

#include "tsunagi/core/options.hpp"

#include <cstddef>

namespace tsunagi::detail
{
    // Memory from mmap, its size is rounded up to whole huge pages
    class PageMemory
    {
    public:
        // Constructor, throws std::system_error on failure
        PageMemory(std::size_t size, HugePageMode mode);

        // Destructor
        ~PageMemory();

        // Kernel can keep this address, so it can't be copied or moved
        PageMemory(const PageMemory &) = delete;
        PageMemory &operator=(const PageMemory &) = delete;

        char *data() const;
        std::size_t size() const;

        // Is the memory on reserved huge pages, otherwise it asks for transparent huge pages
        bool huge_pages() const;

    private:
        char *data_;
        std::size_t size_;
        bool huge_pages_;
    };
} // namespace tsunagi::detail
