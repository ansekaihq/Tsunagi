#include "tsunagi/core/page_memory.hpp"

#include <linux/mman.h>
#include <sys/mman.h>

#include <cerrno>
#include <system_error>

/**
 * Usings
 */
using PageMemory = tsunagi::detail::PageMemory;

/**
 * Constants
 */
constexpr std::size_t kHugePageSize = 2 * 1024 * 1024;

PageMemory::PageMemory(std::size_t size, HugePageMode mode)
    : data_(nullptr), size_((size + kHugePageSize - 1) / kHugePageSize * kHugePageSize), huge_pages_(false)
{
    void *memory = MAP_FAILED;

    if (mode != HugePageMode::Off)
    {
        memory = ::mmap(nullptr, size_, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | MAP_HUGE_2MB, -1, 0);
    }

    huge_pages_ = memory != MAP_FAILED;

    if (!huge_pages_)
    {
        if (mode == HugePageMode::Hugetlb)
        {
            throw std::system_error(errno, std::system_category(), "mmap hugetlb");
        }

        memory = ::mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (memory == MAP_FAILED)
        {
            throw std::system_error(errno, std::system_category(), "mmap");
        }

        // Reserved pool is empty by default, transparent huge pages don't need one
        ::madvise(memory, size_, mode == HugePageMode::Auto ? MADV_HUGEPAGE : MADV_NOHUGEPAGE);
    }

    data_ = static_cast<char *>(memory);
}

PageMemory::~PageMemory()
{
    ::munmap(data_, size_);
}

/**
 * Getters
 */
char *PageMemory::data() const { return data_; }
std::size_t PageMemory::size() const { return size_; }
bool PageMemory::huge_pages() const { return huge_pages_; }
