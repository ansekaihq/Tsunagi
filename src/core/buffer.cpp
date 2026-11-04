#include "core/buffer.hpp"

#include <linux/mman.h>
#include <sys/mman.h>
#include <sys/uio.h>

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

/**
 * Get the bytes to change them
 */
char *Buffer::mutable_data()
{
    return const_cast<char *>(data().data());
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
        ring_->release(id_);
        ring_ = nullptr;
        size_ = 0;
    }
}

BufferRing::BufferRing(io_uring &ring, unsigned count, unsigned buffer_size, HugePageMode huge_page_mode, BufferMode buffer_mode, bool registered)
    : ring_(ring), buf_ring_(nullptr), memory_(nullptr), memory_size_(0), huge_pages_(false), registered_(registered),
      count_(count), buffer_size_(buffer_size), available_(0), slots_(count)
{
    std::size_t size = std::size_t(count) * buffer_size;
    memory_size_ = (size + kHugePageSize - 1) / kHugePageSize * kHugePageSize;

    void *memory = MAP_FAILED;

    if (huge_page_mode != HugePageMode::Off)
    {
        memory = ::mmap(nullptr, memory_size_, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | MAP_HUGE_2MB, -1, 0);
    }

    huge_pages_ = memory != MAP_FAILED;

    if (!huge_pages_)
    {
        if (huge_page_mode == HugePageMode::Hugetlb)
        {
            throw std::system_error(errno, std::system_category(), "mmap hugetlb");
        }

        memory = ::mmap(nullptr, memory_size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (memory == MAP_FAILED)
        {
            throw std::system_error(errno, std::system_category(), "mmap");
        }

        // Reserved pool is empty by default, transparent huge pages don't need one
        ::madvise(memory, memory_size_, huge_page_mode == HugePageMode::Auto ? MADV_HUGEPAGE : MADV_NOHUGEPAGE);
    }

    memory_ = static_cast<char *>(memory);

    // Destructor does not run if the constructor throws
    if (registered_)
    {
        iovec region{memory_, memory_size_};

        int ret = io_uring_register_buffers(&ring_, &region, 1);
        if (ret < 0)
        {
            ::munmap(memory_, memory_size_);
            throw std::system_error(-ret, std::system_category(), "io_uring_register_buffers");
        }
    }

    int ret = 0;
    unsigned flags = buffer_mode == BufferMode::Incremental ? IOU_PBUF_RING_INC : 0;

    buf_ring_ = io_uring_setup_buf_ring(&ring_, count_, kBufferGroup, flags, &ret);
    if (buf_ring_ == nullptr)
    {
        if (registered_)
        {
            io_uring_unregister_buffers(&ring_);
        }

        ::munmap(memory_, memory_size_);
        throw std::system_error(-ret, std::system_category(), "io_uring_setup_buf_ring");
    }

    for (unsigned id = 0; id < count_; id++)
    {
        provide(static_cast<uint16_t>(id));
    }
}

BufferRing::~BufferRing()
{
    io_uring_free_buf_ring(&ring_, buf_ring_, count_, kBufferGroup);

    if (registered_)
    {
        io_uring_unregister_buffers(&ring_);
    }

    ::munmap(memory_, memory_size_);
}

/**
 * Getters
 */
uint16_t BufferRing::group() const { return kBufferGroup; }
unsigned BufferRing::buffer_size() const { return buffer_size_; }
bool BufferRing::huge_pages() const { return huge_pages_; }
bool BufferRing::registered() const { return registered_; }
unsigned BufferRing::available() const { return available_; }

/**
 * Is this data in the memory of the ring
 */
bool BufferRing::contains(std::string_view data) const
{
    return data.data() >= memory_ && data.data() + data.size() <= memory_ + memory_size_;
}

/**
 * Get the memory of a buffer
 */
char *BufferRing::address(uint16_t id) const
{
    return memory_ + std::size_t(id) * buffer_size_;
}

/**
 * Get where the next CQE of a buffer starts
 */
char *BufferRing::cursor(uint16_t id) const
{
    return address(id) + slots_[id].consumed;
}

/**
 * Take the bytes that a CQE reports
 */
Buffer BufferRing::take(uint16_t id, std::size_t consumed, uint32_t flags)
{
    return take(id, consumed, flags, 0, consumed);
}

Buffer BufferRing::take(uint16_t id, std::size_t consumed, uint32_t flags, std::size_t offset, std::size_t size)
{
    Slot &slot = slots_[id];

    std::size_t start = slot.consumed + offset;

    slot.consumed += consumed;
    slot.references++;
    slot.finished = !(flags & IORING_CQE_F_BUF_MORE);

    // The kernel keeps filling an unfinished buffer
    if (slot.finished)
    {
        available_--;
    }

    return Buffer(this, id, size, start);
}

/**
 * Drop a reference of a taken buffer
 */
void BufferRing::release(uint16_t id)
{
    Slot &slot = slots_[id];
    slot.references--;

    // Bytes of an unfinished buffer are shared with the next CQEs
    if (slot.references > 0 || !slot.finished)
    {
        return;
    }

    slot = {};
    provide(id);

    if (!waiters_.empty())
    {
        BufferWaiter *waiter = waiters_.front();
        waiters_.pop_front();

        waiter->resume();
    }
}

/**
 * Give a buffer to the kernel
 */
void BufferRing::provide(uint16_t id)
{
    io_uring_buf_ring_add(buf_ring_, address(id), buffer_size_, id, io_uring_buf_ring_mask(count_), 0);
    io_uring_buf_ring_advance(buf_ring_, 1);
    available_++;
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
