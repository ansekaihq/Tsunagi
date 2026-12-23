#include "tsunagi/net/tcp/write_operation.hpp"

#include "tsunagi/core/loop.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <system_error>
#include <utility>
#include <vector>

/**
 * Usings
 */
using WriteOperation = tsunagi::net::tcp::detail::WriteOperation;
using WriteCallback = tsunagi::net::tcp::WriteCallback;

/**
 * Constants
 */
constexpr std::size_t kPipeSize = 1024 * 1024; // Most that a pipe takes without privileges by default

WriteOperation::WriteOperation(tsunagi::Loop &loop, int fd, bool fixed)
    : Operation(loop, fd, fixed), sent_(0), in_flight_(0), pipe_{-1, -1}, piped_(0), msg_{}
{
}

WriteOperation::~WriteOperation()
{
    for (PendingWrite &pending : writes_)
    {
        close_file(pending);
    }

    if (pipe_[0] >= 0)
    {
        ::close(pipe_[0]);
        ::close(pipe_[1]);
    }
}

/**
 * Add to the queue
 */
void WriteOperation::write(std::string_view data, tsunagi::Buffer owner, WriteCallback callback, tsunagi::WriteMode mode)
{
    enqueue({Kind::Data, data, std::move(owner), mode, 0, std::move(callback)}, data.size());
}

void WriteOperation::write(tsunagi::WriteBuffer buffer, WriteCallback callback, tsunagi::WriteMode mode)
{
    std::string_view data = buffer.view();

    PendingWrite pending{Kind::Data, data, tsunagi::Buffer(), mode, 0, std::move(callback)};
    pending.write_owner = std::move(buffer);

    enqueue(std::move(pending), data.size());
}

/**
 * Add a part of a file to the queue
 */
void WriteOperation::send_file(int file_fd, bool owned, std::size_t offset, std::size_t size, WriteCallback callback)
{
    if (pipe_[0] < 0)
    {
        if (::pipe2(pipe_, O_CLOEXEC) < 0)
        {
            int error = errno;

            pipe_[0] = -1;

            if (owned)
            {
                ::close(file_fd);
            }

            throw std::system_error(error, std::system_category(), "pipe2");
        }

        // Only a bigger pipe is faster, a small one still works
        ::fcntl(pipe_[0], F_SETPIPE_SZ, kPipeSize);
    }

    PendingWrite pending{Kind::File, {}, tsunagi::Buffer(), tsunagi::WriteMode::Normal, 0, std::move(callback)};
    pending.file_fd = file_fd;
    pending.file_owned = owned;
    pending.file_start = offset;
    pending.file_size = size;

    enqueue(std::move(pending), size);
}

/**
 * Add the end of the writes to the queue
 */
void WriteOperation::shutdown(WriteCallback callback)
{
    enqueue({Kind::Shutdown, {}, tsunagi::Buffer(), tsunagi::WriteMode::Normal, 0, std::move(callback)}, 0);
}

bool WriteOperation::zero_copy_in_flight() const
{
    if (!armed() || writes_.empty())
    {
        return false;
    }

    tsunagi::WriteMode mode = writes_.front().mode;

    return writes_.front().kind == Kind::Data && (mode == tsunagi::WriteMode::Zctx || mode == tsunagi::WriteMode::ZctxFixed);
}

/**
 * Get the counter of queued bytes
 */
tsunagi::detail::WriteBudget &WriteOperation::budget()
{
    return budget_;
}

/**
 * Add to the queue and start
 */
void WriteOperation::enqueue(PendingWrite pending, std::size_t bytes)
{
    writes_.push_back(std::move(pending));
    budget_.add(bytes);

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

    in_flight_ = 1;

    if (pending.kind == Kind::Shutdown)
    {
        io_uring_prep_shutdown(sqe, fd(), SHUT_WR);
        return;
    }

    if (pending.kind == Kind::File)
    {
        prepare_file(sqe, pending);
        return;
    }

    std::string_view rest = pending.data.substr(pending.offset, tsunagi::detail::kMaxStep);
    int index = loop().fixed_index(rest);

    switch (pending.mode)
    {
    case tsunagi::WriteMode::Coalesced:
        prepare_coalesced(sqe);
        break;
    case tsunagi::WriteMode::ZctxFixed:
        // Only the registered memory has an index, the rest pins its pages like Zctx
        if (index >= 0)
        {
            io_uring_prep_send_zc_fixed(sqe, fd(), rest.data(), rest.size(), MSG_NOSIGNAL, 0, index);
            break;
        }
        [[fallthrough]];
    case tsunagi::WriteMode::Zctx:
        io_uring_prep_send_zc(sqe, fd(), rest.data(), rest.size(), MSG_NOSIGNAL, 0);
        break;
    case tsunagi::WriteMode::Normal:
        io_uring_prep_send(sqe, fd(), rest.data(), rest.size(), MSG_NOSIGNAL);
        break;
    }
}

/**
 * Fill the SQE with the step of a file
 */
void WriteOperation::prepare_file(io_uring_sqe *sqe, const PendingWrite &pending)
{
    if (piped_ > 0)
    {
        io_uring_prep_splice(sqe, pipe_[0], -1, fd(), -1, piped_, SPLICE_F_MOVE);
        return;
    }

    std::size_t left = pending.file_size - pending.offset;

    io_uring_prep_splice(sqe, pending.file_fd, pending.file_start + pending.offset, pipe_[1], -1,
                         std::min(left, kPipeSize), SPLICE_F_MOVE);
}

/**
 * The pipe is a normal FD, only the socket can be a direct descriptor
 */
bool WriteOperation::uses_fixed_file() const
{
    bool to_pipe = !writes_.empty() && writes_.front().kind == Kind::File && piped_ == 0;

    return !to_pipe && Operation::uses_fixed_file();
}

/**
 * Fill the SQE with the coalesced writes at the front of the queue
 */
void WriteOperation::prepare_coalesced(io_uring_sqe *sqe)
{
    in_flight_ = 0;

    for (const PendingWrite &pending : writes_)
    {
        if (pending.kind != Kind::Data || pending.mode != tsunagi::WriteMode::Coalesced || in_flight_ == kMaxCoalesced)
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

    res = (flags & IORING_CQE_F_NOTIF) ? sent_ : res;

    PendingWrite &pending = writes_.front();

    // Zero copy needs locked memory and the budget of the user can run out, a normal send doesn't care about it
    bool zero_copy = pending.mode == tsunagi::WriteMode::Zctx || pending.mode == tsunagi::WriteMode::ZctxFixed;
    if (zero_copy && (res == -ENOMEM || res == -ENOBUFS))
    {
        pending.mode = tsunagi::WriteMode::Normal;
        arm();
        return;
    }

    if (pending.kind == Kind::File)
    {
        advance_file(res);
    }
    else
    {
        advance(res);
    }
}

/**
 * Handle the result of a step of a file
 */
void WriteOperation::advance_file(int res)
{
    if (res < 0)
    {
        fail(-res);
        return;
    }

    PendingWrite &pending = writes_.front();
    tsunagi::DrainCallback drain;

    if (piped_ == 0 && res > 0)
    {
        piped_ = res;
        arm();
        return;
    }

    if (piped_ == 0)
    {
        // The file ended before the size
        drain = budget_.remove(pending.file_size - pending.offset);
        pending.file_size = pending.offset;
    }
    else
    {
        piped_ -= res;
        pending.offset += res;
        drain = budget_.remove(res);
    }

    if (piped_ > 0 || pending.offset < pending.file_size)
    {
        arm();

        if (drain)
        {
            drain();
        }

        return;
    }

    auto done = std::move(pending);
    writes_.pop_front();
    close_file(done);

    if (!writes_.empty())
    {
        arm();
    }

    // Stream can destroy this object from the callback, nothing can run after it
    if (done.callback)
    {
        done.callback(done.offset);
    }

    if (drain)
    {
        drain();
    }
}

/**
 * Close the file of a finished write
 */
void WriteOperation::close_file(PendingWrite &pending)
{
    if (pending.file_owned)
    {
        ::close(pending.file_fd);
        pending.file_owned = false;
    }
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

    tsunagi::DrainCallback drain = budget_.remove(res);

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

    if (drain)
    {
        drain();
    }
}

/**
 * Fail everything in the queue
 */
void WriteOperation::fail(int error)
{
    auto failed = std::move(writes_);
    writes_.clear();
    budget_.clear();
    piped_ = 0;

    for (auto &pending : failed)
    {
        close_file(pending);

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
