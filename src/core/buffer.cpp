#include "core/buffer.hpp"

#include <linux/mman.h>
#include <sys/mman.h>

#include <algorithm>
#include <cerrno>
#include <system_error>
#include <utility>

/**
 * Usings
 */
using Buffer = kagune::Buffer;
using BufferRing = kagune::detail::BufferRing;
using BufferWaiter = kagune::detail::BufferWaiter;

/**
 * Constants
 */
constexpr uint16_t kBufferGroup = 0;
constexpr std::size_t kHugePageSize = 2 * 1024 * 1024;

Buffer::Buffer() : ring_(nullptr), id_(0), size_(0), offset_(0)
{
}

Buffer::Buffer(BufferRing *ring, uint16_t id, std::size_t size, std::size_t offset)
    : ring_(ring), id_(id), size_(size), offset_(offset)
{
}

Buffer::~Buffer()
{
    reset();
}

/**
 * Move
 */
Buffer::Buffer(Buffer &&other) noexcept
    : ring_(std::exchange(other.ring_, nullptr)), id_(other.id_), size_(std::exchange(other.size_, 0)), offset_(other.offset_)
{
}

Buffer &Buffer::operator=(Buffer &&other) noexcept
{
    if (this != &other)
    {
        reset();
        ring_ = std::exchange(other.ring_, nullptr);
        id_ = other.id_;
        size_ = std::exchange(other.size_, 0);
        offset_ = other.offset_;
    }

    return *this;
}

/**
 * Get the bytes
 */
std::string_view Buffer::data() const
{
    if (ring_ == nullptr)
    {
        return {};
    }

    return {ring_->address(id_) + offset_, size_};
}

std::size_t Buffer::size() const { return size_; }
bool Buffer::empty() const { return size_ == 0; }

/**
 * Give the memory back
 */
void Buffer::reset()
{
    if (ring_ != nullptr)
    {
        ring_->recycle(id_);
        ring_ = nullptr;
        size_ = 0;
    }
}

BufferRing::BufferRing(io_uring &ring, unsigned count, unsigned buffer_size, HugePageMode mode)
    : ring_(ring), buf_ring_(nullptr), memory_(nullptr), memory_size_(0), huge_pages_(false), count_(count),
      buffer_size_(buffer_size), available_(0)
{
    std::size_t size = std::size_t(count) * buffer_size;
    memory_size_ = (size + kHugePageSize - 1) / kHugePageSize * kHugePageSize;

    void *memory = MAP_FAILED;

    if (mode != HugePageMode::Off)
    {
        memory = ::mmap(nullptr, memory_size_, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | MAP_HUGE_2MB, -1, 0);
    }

    huge_pages_ = memory != MAP_FAILED;

    if (!huge_pages_)
    {
        if (mode == HugePageMode::Hugetlb)
        {
            throw std::system_error(errno, std::system_category(), "mmap hugetlb");
        }

        memory = ::mmap(nullptr, memory_size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (memory == MAP_FAILED)
        {
            throw std::system_error(errno, std::system_category(), "mmap");
        }

        // Reserved pool is empty by default, transparent huge pages don't need one
        ::madvise(memory, memory_size_, mode == HugePageMode::Auto ? MADV_HUGEPAGE : MADV_NOHUGEPAGE);
    }

    memory_ = static_cast<char *>(memory);

    int ret = 0;
    buf_ring_ = io_uring_setup_buf_ring(&ring_, count_, kBufferGroup, 0, &ret);
    if (buf_ring_ == nullptr)
    {
        // Destructor does not run if the constructor throws
        ::munmap(memory_, memory_size_);
        throw std::system_error(-ret, std::system_category(), "io_uring_setup_buf_ring");
    }

    for (unsigned id = 0; id < count_; id++)
    {
        recycle(static_cast<uint16_t>(id));
    }
}

BufferRing::~BufferRing()
{
    io_uring_free_buf_ring(&ring_, buf_ring_, count_, kBufferGroup);
    ::munmap(memory_, memory_size_);
}

/**
 * Getters
 */
uint16_t BufferRing::group() const { return kBufferGroup; }
unsigned BufferRing::buffer_size() const { return buffer_size_; }
bool BufferRing::huge_pages() const { return huge_pages_; }
unsigned BufferRing::available() const { return available_; }

/**
 * Take the buffer that a CQE reports
 */
Buffer BufferRing::take(uint16_t id, std::size_t size, std::size_t offset)
{
    available_--;

    return Buffer(this, id, size, offset);
}

/**
 * Get the memory of a buffer
 */
char *BufferRing::address(uint16_t id) const
{
    return memory_ + std::size_t(id) * buffer_size_;
}

/**
 * Give a buffer back to the kernel
 */
void BufferRing::recycle(uint16_t id)
{
    io_uring_buf_ring_add(buf_ring_, address(id), buffer_size_, id, io_uring_buf_ring_mask(count_), 0);
    io_uring_buf_ring_advance(buf_ring_, 1);
    available_++;

    if (!waiters_.empty())
    {
        BufferWaiter *waiter = waiters_.front();
        waiters_.pop_front();

        waiter->resume();
    }
}

/**
 * Add or remove a waiter
 */
void BufferRing::park(BufferWaiter *waiter)
{
    waiters_.push_back(waiter);
}

void BufferRing::unpark(BufferWaiter *waiter)
{
    std::erase(waiters_, waiter);
}
