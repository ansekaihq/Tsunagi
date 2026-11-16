#include "tsunagi/net/udp/send_operation.hpp"

#include "tsunagi/core/loop.hpp"

#include <netinet/in.h>
#include <sys/socket.h>

#include <cerrno>
#include <utility>

/**
 * Usings
 */
using SendOperation = tsunagi::net::udp::detail::SendOperation;
using SendCallback = tsunagi::net::udp::SendCallback;

SendOperation::SendOperation(tsunagi::Loop &loop, int fd) : Operation(loop, fd), sent_(0)
{
}

/**
 * Add to the queue
 */
void SendOperation::send(std::string_view data, tsunagi::Buffer owner, const tsunagi::net::Address &to, SendCallback callback, tsunagi::WriteMode mode)
{
    sends_.push_back({data, std::move(owner), to, mode, std::move(callback)});
    budget_.add(data.size());

    if (!armed())
    {
        arm();
    }
}

void SendOperation::send(tsunagi::WriteBuffer buffer, const tsunagi::net::Address &to, SendCallback callback, tsunagi::WriteMode mode)
{
    std::string_view data = buffer.view();

    sends_.push_back({data, tsunagi::Buffer(), to, mode, std::move(callback), std::move(buffer)});
    budget_.add(data.size());

    if (!armed())
    {
        arm();
    }
}

/**
 * Get the counter of queued bytes
 */
tsunagi::detail::WriteBudget &SendOperation::budget()
{
    return budget_;
}

/**
 * Fill the SQE
 */
void SendOperation::prepare(io_uring_sqe *sqe)
{
    const PendingSend &pending = sends_.front();
    const sockaddr *addr = pending.to.native();
    socklen_t addr_size = pending.to.size();
    int index = loop().fixed_index(pending.data);

    switch (pending.mode)
    {
    case tsunagi::WriteMode::ZctxFixed:
        // Only the registered memory has an index, the rest pins its pages like Zctx
        if (index >= 0)
        {
            io_uring_prep_send_zc_fixed(sqe, fd(), pending.data.data(), pending.data.size(), MSG_NOSIGNAL, 0, index);
            io_uring_prep_send_set_addr(sqe, addr, addr_size);
            break;
        }
        [[fallthrough]];
    case tsunagi::WriteMode::Zctx:
        io_uring_prep_send_zc(sqe, fd(), pending.data.data(), pending.data.size(), MSG_NOSIGNAL, 0);
        io_uring_prep_send_set_addr(sqe, addr, addr_size);
        break;
    case tsunagi::WriteMode::Normal:
    case tsunagi::WriteMode::Coalesced:
        io_uring_prep_sendto(sqe, fd(), pending.data.data(), pending.data.size(), MSG_NOSIGNAL, addr, addr_size);
        break;
    }
}

/**
 * Decode the CQE
 */
void SendOperation::finish(int res, uint32_t flags)
{
    // Kernel still uses the memory of a zero copy send, a notification will follow
    if (flags & IORING_CQE_F_MORE)
    {
        sent_ = res;
        return;
    }

    res = (flags & IORING_CQE_F_NOTIF) ? sent_ : res;

    // Zero copy needs locked memory and the budget of the user can run out, a normal send doesn't care about it
    PendingSend &pending = sends_.front();
    bool zero_copy = pending.mode == tsunagi::WriteMode::Zctx || pending.mode == tsunagi::WriteMode::ZctxFixed;
    if (zero_copy && (res == -ENOMEM || res == -ENOBUFS))
    {
        pending.mode = tsunagi::WriteMode::Normal;
        arm();
        return;
    }

    advance(res);
}

/**
 * Handle the result of a send
 */
void SendOperation::advance(int res)
{
    auto done = std::move(sends_.front());
    sends_.pop_front();

    tsunagi::DrainCallback drain = budget_.remove(done.data.size());

    if (!sends_.empty())
    {
        arm();
    }

    // Socket can destroy this object from the callback, nothing can run after it
    if (done.callback && res < 0)
    {
        done.callback(std::unexpected(std::error_code(-res, std::system_category())));
    }
    else if (done.callback)
    {
        done.callback(static_cast<std::size_t>(res));
    }

    if (drain)
    {
        drain();
    }
}

/**
 * The last CQE means that the kernel left the memory, now the user can free it
 */
void SendOperation::discard(int, uint32_t)
{
    if (armed())
    {
        return;
    }

    auto failed = std::move(sends_);
    sends_.clear();
    budget_.clear();

    for (auto &pending : failed)
    {
        if (pending.callback)
        {
            pending.callback(std::unexpected(std::error_code(ECANCELED, std::system_category())));
        }
    }
}
