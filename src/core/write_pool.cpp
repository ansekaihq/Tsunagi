#include "tsunagi/core/write_pool.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility>

/**
 * Usings
 */
using WriteBuffer = tsunagi::WriteBuffer;
using WritePool = tsunagi::detail::WritePool;
using WriteStats = tsunagi::WriteStats;

/**
 * Constants
 */
constexpr int kHeapClass = -1;

namespace
{
    // Total size of the slots
    std::size_t region_size(const tsunagi::LoopOptions &options)
    {
        return options.write_small_count * tsunagi::kWriteSmallSize +
               options.write_medium_count * tsunagi::kWriteMediumSize +
               options.write_large_count * tsunagi::kWriteLargeSize;
    }
} // namespace

WriteBuffer::WriteBuffer() : pool_(nullptr), data_(nullptr), size_(0), capacity_(0), size_class_(kHeapClass)
{
}

WriteBuffer::WriteBuffer(detail::WritePool *pool, char *data, std::size_t capacity, int size_class)
    : pool_(pool), data_(data), size_(0), capacity_(capacity), size_class_(size_class)
{
}

WriteBuffer::~WriteBuffer()
{
    reset();
}

/**
 * Move
 */
WriteBuffer::WriteBuffer(WriteBuffer &&other) noexcept
    : pool_(std::exchange(other.pool_, nullptr)), data_(std::exchange(other.data_, nullptr)),
      size_(std::exchange(other.size_, 0)), capacity_(std::exchange(other.capacity_, 0)), size_class_(other.size_class_)
{
}

WriteBuffer &WriteBuffer::operator=(WriteBuffer &&other) noexcept
{
    if (this != &other)
    {
        reset();

        pool_ = std::exchange(other.pool_, nullptr);
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
        capacity_ = std::exchange(other.capacity_, 0);
        size_class_ = other.size_class_;
    }

    return *this;
}

/**
 * Add bytes to the end
 */
bool WriteBuffer::append(std::string_view data)
{
    if (data.size() > capacity_ - size_)
    {
        return false;
    }

    std::memcpy(data_ + size_, data.data(), data.size());
    size_ += data.size();

    return true;
}

/**
 * Get the memory to fill it directly
 */
char *WriteBuffer::data()
{
    return data_;
}

/**
 * Set the used size
 */
bool WriteBuffer::resize(std::size_t size)
{
    if (size > capacity_)
    {
        return false;
    }

    size_ = size;

    return true;
}

/**
 * Forget the bytes
 */
void WriteBuffer::clear()
{
    size_ = 0;
}

/**
 * Getters
 */
std::string_view WriteBuffer::view() const { return {data_, size_}; }
std::size_t WriteBuffer::size() const { return size_; }
std::size_t WriteBuffer::capacity() const { return capacity_; }
bool WriteBuffer::pooled() const { return size_class_ != kHeapClass; }

/**
 * Give the memory back
 */
void WriteBuffer::reset()
{
    if (pool_ != nullptr)
    {
        pool_->release(data_, capacity_, size_class_);

        pool_ = nullptr;
        data_ = nullptr;
        size_ = 0;
        capacity_ = 0;
    }
}

WritePool::WritePool(const LoopOptions &options)
    : memory_(std::max<std::size_t>(region_size(options), 1), options.huge_page_mode), overflow_limit_(options.write_overflow_limit)
{
    classes_ = {{kWriteSmallSize, {}}, {kWriteMediumSize, {}}, {kWriteLargeSize, {}}};

    const unsigned counts[] = {options.write_small_count, options.write_medium_count, options.write_large_count};
    char *next = memory_.data();

    for (std::size_t index = 0; index < classes_.size(); index++)
    {
        for (unsigned slot = 0; slot < counts[index]; slot++)
        {
            classes_[index].free.push_back(next);
            next += classes_[index].slot_size;
        }
    }
}

/**
 * Get memory for at least size bytes
 */
std::optional<WriteBuffer> WritePool::allocate(std::size_t size)
{
    for (std::size_t index = 0; index < classes_.size(); index++)
    {
        SizeClass &size_class = classes_[index];

        if (size <= size_class.slot_size && !size_class.free.empty())
        {
            char *data = size_class.free.back();
            size_class.free.pop_back();
            stats_.pool_allocations++;

            return WriteBuffer(this, data, size_class.slot_size, static_cast<int>(index));
        }
    }

    // A size of zero still needs a real pointer
    std::size_t capacity = std::max<std::size_t>(size, 1);

    if (capacity > overflow_limit_ - stats_.overflow_bytes)
    {
        stats_.failed_allocations++;
        return std::nullopt;
    }

    char *data = static_cast<char *>(std::malloc(capacity));
    if (data == nullptr)
    {
        stats_.failed_allocations++;
        return std::nullopt;
    }

    stats_.overflow_allocations++;
    stats_.overflow_bytes += capacity;

    return WriteBuffer(this, data, capacity, kHeapClass);
}

/**
 * Take back the memory of a buffer
 */
void WritePool::release(char *data, std::size_t capacity, int size_class)
{
    if (size_class == kHeapClass)
    {
        std::free(data);
        stats_.overflow_bytes -= capacity;
        return;
    }

    classes_[size_class].free.push_back(data);
}

/**
 * Get the region
 */
char *WritePool::data() const { return memory_.data(); }
std::size_t WritePool::size() const { return memory_.size(); }

/**
 * Is this data in the region
 */
bool WritePool::contains(std::string_view data) const
{
    return data.data() >= memory_.data() && data.data() + data.size() <= memory_.data() + memory_.size();
}

/**
 * Get the counters
 */
const WriteStats &WritePool::stats() const
{
    return stats_;
}
