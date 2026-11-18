#include "tsunagi/net/tcp/recv_operation.hpp"

#include <cerrno>
#include <utility>

/**
 * Usings
 */
using RecvOperation = tsunagi::net::tcp::detail::RecvOperation;

RecvOperation::RecvOperation(tsunagi::Loop &loop, int fd, bool fixed, tsunagi::RecvMode mode)
    : BufferOperation(loop, fd, fixed), mode_(mode), paused_(false), cancelling_(false), receiving_(false)
{
}

/**
 * Stop taking bytes
 */
void RecvOperation::pause()
{
    if (paused_)
    {
        return;
    }

    paused_ = true;
    receiving_ = armed() || parked();

    if (parked())
    {
        leave_park();
    }
    else if (armed() && !cancelling_)
    {
        cancelling_ = true;
        loop().cancel(this);
    }
}

/**
 * Take bytes again
 */
void RecvOperation::unpause()
{
    if (!paused_)
    {
        return;
    }

    paused_ = false;

    // A recv that is still being cancelled starts again with its last CQE
    if (receiving_ && !armed())
    {
        arm();
    }
}

bool RecvOperation::paused() const
{
    return paused_;
}

/**
 * A paused recv delivers again after unpause
 */
bool RecvOperation::active() const
{
    return BufferOperation::active() || (paused_ && receiving_);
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

    // The last CQE of a recv a pause stopped, an unpause that came meanwhile starts it again
    if (cancelling_ && !armed())
    {
        cancelling_ = false;

        if (res == -ECANCELED)
        {
            if (!paused_ && receiving_)
            {
                arm();
            }

            return;
        }
    }

    if (res == -ENOBUFS)
    {
        // Nothing is taken while paused, unpause starts it again
        if (!paused_)
        {
            wait_for_buffer();
        }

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
    if (!armed() && mode_ == tsunagi::RecvMode::Multishot && res > 0 && !paused_)
    {
        arm();
    }

    deliver(std::move(buffer));
}
