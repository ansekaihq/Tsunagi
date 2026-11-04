#include "core/buffer.hpp"

#include <algorithm>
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

BufferRing::BufferRing(io_uring &ring, unsigned count, unsigned buffer_size)
    : ring_(ring), buf_ring_(nullptr), memory_(std::make_unique_for_overwrite<char[]>(std::size_t(count) * buffer_size)),
      count_(count), buffer_size_(buffer_size), available_(0)
{
    int ret = 0;
    buf_ring_ = io_uring_setup_buf_ring(&ring_, count_, kBufferGroup, 0, &ret);
    if (buf_ring_ == nullptr)
    {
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
}

/**
 * Getters
 */
uint16_t BufferRing::group() const { return kBufferGroup; }
unsigned BufferRing::buffer_size() const { return buffer_size_; }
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
    return memory_.get() + std::size_t(id) * buffer_size_;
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
