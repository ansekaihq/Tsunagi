#include "net/tcp/write_operation.hpp"

#include "core/buffer_ring.hpp"
#include "core/loop.hpp"

#include <cerrno>
#include <utility>
#include <vector>

/**
 * Usings
 */
using WriteOperation = kagune::net::tcp::detail::WriteOperation;
using WriteCallback = kagune::net::tcp::WriteCallback;

WriteOperation::WriteOperation(kagune::Loop &loop, int fd, bool fixed)
    : Operation(loop, fd, fixed), sent_(0), in_flight_(0), msg_{}
{
}

/**
 * Add to the queue
 */
void WriteOperation::write(std::string_view data, kagune::Buffer owner, WriteCallback callback, kagune::WriteMode mode)
{
    writes_.push_back({data, std::move(owner), mode, 0, std::move(callback)});

    // Only one send at a time, so writes can't pass each other
    if (!armed())
    {
        arm();
    }
}

/**
 * Fill the SQE
 */
void WriteOperation::prepare(io_uring_sqe *sqe)
{
    const PendingWrite &pending = writes_.front();
    std::string_view rest = pending.data.substr(pending.offset);
    auto &buffers = loop().buffers();

    in_flight_ = 1;

    switch (pending.mode)
    {
    case kagune::WriteMode::Coalesced:
        prepare_coalesced(sqe);
        break;
    case kagune::WriteMode::ZctxFixed:
        // Only the registered memory has an index, the rest pins its pages like Zctx
        if (buffers.registered() && buffers.contains(rest))
        {
            io_uring_prep_send_zc_fixed(sqe, fd(), rest.data(), rest.size(), MSG_NOSIGNAL, 0, 0);
            break;
        }
        [[fallthrough]];
    case kagune::WriteMode::Zctx:
        io_uring_prep_send_zc(sqe, fd(), rest.data(), rest.size(), MSG_NOSIGNAL, 0);
        break;
    case kagune::WriteMode::Normal:
        io_uring_prep_send(sqe, fd(), rest.data(), rest.size(), MSG_NOSIGNAL);
        break;
    }
}

/**
 * Fill the SQE with the coalesced writes at the front of the queue
 */
void WriteOperation::prepare_coalesced(io_uring_sqe *sqe)
{
    in_flight_ = 0;

    for (const PendingWrite &pending : writes_)
    {
        if (pending.mode != kagune::WriteMode::Coalesced || in_flight_ == kMaxCoalesced)
        {
            break;
        }

        std::string_view rest = pending.data.substr(pending.offset);
        iovecs_[in_flight_++] = {const_cast<char *>(rest.data()), rest.size()};
    }

    msg_.msg_iov = iovecs_;
    msg_.msg_iovlen = in_flight_;

    io_uring_prep_sendmsg(sqe, fd(), &msg_, MSG_NOSIGNAL);
}

/**
 * Decode the CQE
 */
void WriteOperation::finish(int res, uint32_t flags)
{
    // Kernel still uses the memory of a zero copy send, a notification will follow
    if (flags & IORING_CQE_F_MORE)
    {
        sent_ = res;
        return;
    }

    advance((flags & IORING_CQE_F_NOTIF) ? sent_ : res);
}

/**
 * Handle the result of a send
 */
void WriteOperation::advance(int res)
{
    // Rest of the queue can't be sent after a failure
    if (res < 0)
    {
        fail(-res);
        return;
    }

    std::vector<PendingWrite> done;
    std::size_t remaining = res;

    for (unsigned index = 0; index < in_flight_; index++)
    {
        PendingWrite &pending = writes_.front();
        std::size_t left = pending.data.size() - pending.offset;

        // Short send, continue from where it stopped
        if (left > remaining)
        {
            pending.offset += remaining;
            break;
        }

        pending.offset += left;
        remaining -= left;

        done.push_back(std::move(pending));
        writes_.pop_front();
    }

    // Kernel can't move on, don't ask again for the same bytes
    if (res == 0 && done.empty())
    {
        done.push_back(std::move(writes_.front()));
        writes_.pop_front();
    }

    if (!writes_.empty())
    {
        arm();
    }

    // Stream can destroy this object from the callback, nothing can run after it
    for (auto &pending : done)
    {
        if (pending.callback)
        {
            pending.callback(pending.offset);
        }
    }
}

/**
 * Fail everything in the queue
 */
void WriteOperation::fail(int error)
{
    auto failed = std::move(writes_);
    writes_.clear();

    for (auto &pending : failed)
    {
        if (pending.callback)
        {
            pending.callback(std::unexpected(std::error_code(error, std::system_category())));
        }
    }
}

/**
 * The last CQE means that the kernel left the memory, now the user can free it
 */
void WriteOperation::discard(int, uint32_t)
{
    if (!armed())
    {
        fail(ECANCELED);
    }
}
