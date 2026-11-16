#include "tsunagi/core/buffer_ring.hpp"

#include <algorithm>
#include <system_error>

/**
 * Usings
 */
using Buffer = tsunagi::Buffer;
using BufferRing = tsunagi::detail::BufferRing;
using BufferWaiter = tsunagi::detail::BufferWaiter;

/**
 * Constants
 */
constexpr uint16_t kBufferGroup = 0;

BufferRing::BufferRing(io_uring &ring, unsigned count, unsigned buffer_size, HugePageMode huge_page_mode, BufferMode buffer_mode)
    : ring_(ring), buf_ring_(nullptr), memory_(std::size_t(count) * buffer_size, huge_page_mode), count_(count),
      buffer_size_(buffer_size), available_(0), slots_(count)
{
    int ret = 0;
    unsigned flags = buffer_mode == BufferMode::Incremental ? IOU_PBUF_RING_INC : 0;

    buf_ring_ = io_uring_setup_buf_ring(&ring_, count_, kBufferGroup, flags, &ret);
    if (buf_ring_ == nullptr)
    {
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
}

/**
 * Getters
 */
uint16_t BufferRing::group() const { return kBufferGroup; }
unsigned BufferRing::buffer_size() const { return buffer_size_; }
bool BufferRing::huge_pages() const { return memory_.huge_pages(); }
char *BufferRing::data() const { return memory_.data(); }
std::size_t BufferRing::size() const { return memory_.size(); }
unsigned BufferRing::available() const { return available_; }

/**
 * Is this data in the memory of the ring
 */
bool BufferRing::contains(std::string_view data) const
{
    return data.data() >= memory_.data() && data.data() + data.size() <= memory_.data() + memory_.size();
}

/**
 * Get the memory of a buffer
 */
char *BufferRing::address(uint16_t id) const
{
    return memory_.data() + std::size_t(id) * buffer_size_;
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
