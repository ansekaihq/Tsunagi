#include "tsunagi/net/tcp/recv_operation.hpp"

#include <cerrno>
#include <utility>

/**
 * Usings
 */
using RecvOperation = tsunagi::net::tcp::detail::RecvOperation;

RecvOperation::RecvOperation(tsunagi::Loop &loop, int fd, bool fixed, tsunagi::RecvMode mode)
    : BufferOperation(loop, fd, fixed), mode_(mode)
{
}

/**
 * Fill the SQE
 */
void RecvOperation::prepare(io_uring_sqe *sqe)
{
    auto &buffers = loop().buffers();

    if (mode_ == tsunagi::RecvMode::Multishot)
    {
        io_uring_prep_recv_multishot(sqe, fd(), nullptr, 0, 0);
    }
    else
    {
        io_uring_prep_recv(sqe, fd(), nullptr, buffers.buffer_size(), 0);
    }

    sqe->flags |= IOSQE_BUFFER_SELECT;
    sqe->buf_group = buffers.group();
}

/**
 * Decode the CQE
 */
void RecvOperation::finish(int res, uint32_t flags)
{
    auto &buffers = loop().buffers();

    if (res == -ENOBUFS)
    {
        wait_for_buffer();
        return;
    }

    if (res < 0)
    {
        deliver(std::unexpected(std::error_code(-res, std::system_category())));
        return;
    }

    tsunagi::Buffer buffer;
    if (flags & IORING_CQE_F_BUFFER)
    {
        buffer = buffers.take(static_cast<uint16_t>(flags >> IORING_CQE_BUFFER_SHIFT), res, flags);
    }

    // Kernel can end a multi shot recv at any time, keep receiving if the connection is still open
    if (!armed() && mode_ == tsunagi::RecvMode::Multishot && res > 0)
    {
        arm();
    }

    deliver(std::move(buffer));
}
