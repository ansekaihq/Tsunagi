#include "net/tcp/accept_operation.hpp"

#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>

/**
 * Usings
 */
using AcceptOperation = kagune::net::tcp::detail::AcceptOperation;
using Stream = kagune::net::tcp::Stream;

AcceptOperation::AcceptOperation(kagune::Loop &loop, int fd, kagune::AcceptMode mode)
    : Operation(loop, fd), mode_(mode), direct_(loop.options().file_mode == kagune::FileMode::Fixed)
{
}

/**
 * Fill the SQE
 */
void AcceptOperation::prepare(io_uring_sqe *sqe)
{
    // Direct descriptors are not in the FD table, so they have nothing to close on exec
    if (direct_ && mode_ == kagune::AcceptMode::Multishot)
    {
        io_uring_prep_multishot_accept_direct(sqe, fd(), nullptr, nullptr, 0);
    }
    else if (direct_)
    {
        io_uring_prep_accept_direct(sqe, fd(), nullptr, nullptr, 0, IORING_FILE_INDEX_ALLOC);
    }
    else if (mode_ == kagune::AcceptMode::Multishot)
    {
        io_uring_prep_multishot_accept(sqe, fd(), nullptr, nullptr, SOCK_CLOEXEC);
    }
    else
    {
        io_uring_prep_accept(sqe, fd(), nullptr, nullptr, SOCK_CLOEXEC);
    }
}

/**
 * Decode the CQE
 */
void AcceptOperation::finish(int res, uint32_t)
{
    // Kernel can end a multi shot accept at any time, keep accepting if the listener is still fine
    if (!armed() && mode_ == kagune::AcceptMode::Multishot && (res >= 0 || res == -ECONNABORTED))
    {
        arm();
    }

    if (res < 0)
    {
        deliver(std::unexpected(std::error_code(-res, std::system_category())));
    }
    else
    {
        deliver(Stream(loop(), res, direct_));
    }
}

/**
 * Nobody is waiting for a connection of a stopped accept
 */
void AcceptOperation::discard(int res, uint32_t)
{
    if (res >= 0 && direct_)
    {
        loop().close_fixed(res);
    }
    else if (res >= 0)
    {
        ::close(res);
    }
}
