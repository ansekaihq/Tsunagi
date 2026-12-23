#pragma once

#include <cstddef>
#include <string_view>

namespace tsunagi::test
{
    // More than 4 GB of addresses over the same 64 MB, a test of big lengths doesn't need the memory
    class BigBuffer
    {
    public:
        static constexpr std::size_t kPiece = 64ull * 1024 * 1024;
        static constexpr std::size_t kPieces = 65;
        static constexpr std::size_t kSize = kPiece * kPieces;

        BigBuffer();
        ~BigBuffer();

        BigBuffer(const BigBuffer &) = delete;
        BigBuffer &operator=(const BigBuffer &) = delete;

        char *data();
        std::string_view view() const;

    private:
        int fd_;
        char *data_;
    };
} // namespace tsunagi::test
