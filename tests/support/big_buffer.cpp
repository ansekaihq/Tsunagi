#include "support/big_buffer.hpp"

#include "support/test.hpp"

#include <sys/mman.h>
#include <unistd.h>

/**
 * Usings
 */
using tsunagi::test::BigBuffer;

BigBuffer::BigBuffer() : fd_(::memfd_create("tsunagi_big", MFD_CLOEXEC)), data_(nullptr)
{
    TSUNAGI_CHECK(fd_ >= 0 && ::ftruncate(fd_, kPiece) == 0);

    void *space = ::mmap(nullptr, kSize, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);

    TSUNAGI_CHECK(space != MAP_FAILED);
    data_ = static_cast<char *>(space);

    for (std::size_t piece = 0; piece < kPieces; piece++)
    {
        TSUNAGI_CHECK(::mmap(data_ + piece * kPiece, kPiece, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd_, 0) != MAP_FAILED);
    }
}

BigBuffer::~BigBuffer()
{
    ::munmap(data_, kSize);
    ::close(fd_);
}

char *BigBuffer::data()
{
    return data_;
}

std::string_view BigBuffer::view() const
{
    return std::string_view(data_, kSize);
}
