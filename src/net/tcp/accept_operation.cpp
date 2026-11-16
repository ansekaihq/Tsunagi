#include "tsunagi/net/tcp/accept_operation.hpp"

#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>

/**
 * Usings
 */
using AcceptOperation = tsunagi::net::tcp::detail::AcceptOperation;
using Stream = tsunagi::net::tcp::Stream;

/**
 * Constants
 */
constexpr auto kRetryDelay = std::chrono::milliseconds(100);

AcceptOperation::AcceptOperation(tsunagi::Loop &loop, int fd, tsunagi::AcceptMode mode)
    : Operation(loop, fd), mode_(mode), direct_(loop.options().file_mode == tsunagi::FileMode::Fixed), retrying_(false), retry_(loop)
{
}

/**
 * Will the operation deliver more results
 */
bool AcceptOperation::active() const
{
    return armed() || retrying_;
}

/**
 * Fill the SQE
 */
void AcceptOperation::prepare(io_uring_sqe *sqe)
{
    // Direct descriptors are not in the FD table, so they have nothing to close on exec
    if (direct_ && mode_ == tsunagi::AcceptMode::Multishot)
    {
        io_uring_prep_multishot_accept_direct(sqe, fd(), nullptr, nullptr, 0);
    }
    else if (direct_)
    {
        io_uring_prep_accept_direct(sqe, fd(), nullptr, nullptr, 0, IORING_FILE_INDEX_ALLOC);
    }
    else if (mode_ == tsunagi::AcceptMode::Multishot)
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
    bool multishot_ended = !armed() && mode_ == tsunagi::AcceptMode::Multishot;

    // Kernel can end a multi shot accept at any time, keep accepting if the listener is still fine
    if (multishot_ended && (res >= 0 || res == -ECONNABORTED))
    {
        arm();
    }

    // Connections wait in the backlog, trying at once would only burn the CPU until something is free
    if (multishot_ended && (res == -EMFILE || res == -ENFILE || res == -ENOBUFS || res == -ENOMEM))
    {
        retrying_ = true;

        retry_.after(kRetryDelay, [this]
        {
            retrying_ = false;
            arm();
        });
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
