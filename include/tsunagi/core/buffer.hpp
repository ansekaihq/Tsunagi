#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace tsunagi
{
    namespace detail
    {
        class BufferRing;
    } // namespace detail

    // Received bytes, the memory goes back to the loop when this object is destroyed
    class Buffer
    {
    public:
        // Empty buffer
        Buffer();

        Buffer(detail::BufferRing *ring, uint16_t id, std::size_t size, std::size_t offset = 0);

        // Destructor
        ~Buffer();

        // Buffer owns its memory, so it can be moved but not copied
        Buffer(const Buffer &) = delete;
        Buffer &operator=(const Buffer &) = delete;
        Buffer(Buffer &&other) noexcept;
        Buffer &operator=(Buffer &&other) noexcept;

        // Get the bytes, valid until this object is destroyed
        std::string_view data() const;

        // Get the bytes to change them before sending them back
        char *mutable_data();

        std::size_t size() const;
        bool empty() const;

    private:
        // Give the memory back
        void reset();

        detail::BufferRing *ring_;
        uint16_t id_;
        std::size_t size_;
        std::size_t offset_; // Where the bytes start in the memory
    };
} // namespace tsunagi
