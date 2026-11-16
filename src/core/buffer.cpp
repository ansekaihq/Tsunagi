#include "tsunagi/core/buffer.hpp"

#include "tsunagi/core/buffer_ring.hpp"

#include <utility>

/**
 * Usings
 */
using Buffer = tsunagi::Buffer;
using BufferRing = tsunagi::detail::BufferRing;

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
