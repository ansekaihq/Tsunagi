#include "net/tcp.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <utility>
#include <vector>

/**
 * Usings
 */
using Socket = kagune::net::Socket;

using Listener = kagune::net::tcp::Listener;
using Stream = kagune::net::tcp::Stream;
using Operation = kagune::detail::Operation;
using AcceptOperation = kagune::net::tcp::detail::AcceptOperation;
using AcceptCallback = kagune::net::tcp::AcceptCallback;
using AcceptResult = kagune::net::tcp::AcceptResult;
using RecvOperation = kagune::net::tcp::detail::RecvOperation;
using RecvCallback = kagune::net::tcp::RecvCallback;
using RecvResult = kagune::net::tcp::RecvResult;
using WriteOperation = kagune::net::tcp::detail::WriteOperation;
using WriteCallback = kagune::net::tcp::WriteCallback;

/**
 * Constants
 */
constexpr int kDefaultBacklog = SOMAXCONN;

namespace
{
    // Delivers accept results to a callback
    class CallbackAccept : public AcceptOperation
    {
    public:
        CallbackAccept(kagune::Loop &loop, int fd, kagune::AcceptMode mode, AcceptCallback callback)
            : AcceptOperation(loop, fd, mode), callback_(std::move(callback))
        {
        }

    protected:
        void deliver(AcceptResult result) override
        {
            if (armed())
            {
                callback_(std::move(result));
                return;
            }

            // Listener can destroy this object from the callback, so it can't run from the member
            auto callback = std::move(callback_);
            callback(std::move(result));
        }

    private:
        AcceptCallback callback_;
    };

    // Delivers recv results to a callback
    class CallbackRecv : public RecvOperation
    {
    public:
        CallbackRecv(kagune::Loop &loop, int fd, bool fixed, kagune::RecvMode mode, RecvCallback callback)
            : RecvOperation(loop, fd, fixed, mode), callback_(std::move(callback))
        {
        }

    protected:
        void deliver(RecvResult result) override
        {
            if (armed())
            {
                callback_(std::move(result));
                return;
            }

            // Stream can destroy this object from the callback, so it can't run from the member
            auto callback = std::move(callback_);
            callback(std::move(result));
        }

    private:
        RecvCallback callback_;
    };
} // namespace

Stream::Stream(kagune::Loop &loop, int fd, bool fixed) : loop_(&loop), fixed_(fixed)
{
    set_fd(fd);
}

Stream::~Stream()
{
    close();
}

/**
 * Call the callback for received data
 */
void Stream::on_recv(RecvCallback callback, kagune::RecvMode mode)
{
    if (fd() == kInvalidFd)
    {
        throw std::system_error(EBADF, std::system_category(), "on_recv");
    }

    if (recv_ && (recv_->armed() || recv_->parked()))
    {
        throw std::system_error(EALREADY, std::system_category(), "on_recv");
    }

    recv_ = std::make_unique<CallbackRecv>(*loop_, fd(), fixed_, mode, std::move(callback));
    recv_->arm();
}

/**
 * Write the whole data
 */
void Stream::write(std::string_view data, WriteCallback callback, kagune::WriteMode mode)
{
    enqueue(data, kagune::Buffer(), std::move(callback), mode);
}

void Stream::write(kagune::Buffer buffer, WriteCallback callback, kagune::WriteMode mode)
{
    std::string_view data = buffer.data();
    enqueue(data, std::move(buffer), std::move(callback), mode);
}

/**
 * Add to the write queue
 */
void Stream::enqueue(std::string_view data, kagune::Buffer owner, WriteCallback callback, kagune::WriteMode mode)
{
    if (fd() == kInvalidFd)
    {
        throw std::system_error(EBADF, std::system_category(), "write");
    }

    if (!write_)
    {
        write_ = std::make_unique<detail::WriteOperation>(*loop_, fd(), fixed_);
    }

    write_->write(data, std::move(owner), std::move(callback), mode);
}

/**
 * Stop the operations and close the FD
 */
void Stream::close()
{
    Operation::stop(std::move(recv_));
    Operation::stop(std::move(write_));

    if (fixed_ && fd() != kInvalidFd)
    {
        loop_->close_fixed(release_fd());
        return;
    }

    Socket::close();
}

/**
 * Get Protocol of this socket
 */
kagune::Protocol Stream::proto()
{
    return kagune::Protocol::Tcp;
}

/**
 * Get the loop of this stream
 */
kagune::Loop *Stream::loop() const
{
    return loop_;
}

RecvOperation::RecvOperation(kagune::Loop &loop, int fd, bool fixed, kagune::RecvMode mode)
    : BufferOperation(loop, fd, fixed), mode_(mode)
{
}

/**
 * Fill the SQE
 */
void RecvOperation::prepare(io_uring_sqe *sqe)
{
    auto &buffers = loop().buffers();

    if (mode_ == kagune::RecvMode::Multishot)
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

    kagune::Buffer buffer;
    if (flags & IORING_CQE_F_BUFFER)
    {
        buffer = buffers.take(static_cast<uint16_t>(flags >> IORING_CQE_BUFFER_SHIFT), res, flags);
    }

    // Kernel can end a multi shot recv at any time, keep receiving if the connection is still open
    if (!armed() && mode_ == kagune::RecvMode::Multishot && res > 0)
    {
        arm();
    }

    deliver(std::move(buffer));
}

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

/**
 * Listen an port
 */
Listener Listener::listen(kagune::Loop &loop, uint16_t port, kagune::AcceptMode mode, kagune::PortMode port_mode)
{
    Listener listener;
    listener.loop_ = &loop;
    listener.mode_ = mode;

    // Listener owns the FD from here, so failures below close it
    listener.set_fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (listener.fd() == kInvalidFd)
    {
        throw std::system_error(errno, std::system_category(), "socket");
    }

    // Allow restarting on a port that is still in TIME_WAIT
    int reuse = 1;
    if (::setsockopt(listener.fd(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0)
    {
        throw std::system_error(errno, std::system_category(), "setsockopt");
    }

    // Accepted streams get this from the listener, so small writes don't wait for each other
    int no_delay = 1;
    if (::setsockopt(listener.fd(), IPPROTO_TCP, TCP_NODELAY, &no_delay, sizeof(no_delay)) < 0)
    {
        throw std::system_error(errno, std::system_category(), "setsockopt");
    }

    if (port_mode == kagune::PortMode::Shared &&
        ::setsockopt(listener.fd(), SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse)) < 0)
    {
        throw std::system_error(errno, std::system_category(), "setsockopt");
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (::bind(listener.fd(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0)
    {
        throw std::system_error(errno, std::system_category(), "bind");
    }

    if (::listen(listener.fd(), kDefaultBacklog) < 0)
    {
        throw std::system_error(errno, std::system_category(), "listen");
    }

    return listener;
}

Listener::~Listener()
{
    close();
}

/**
 * Call the callback for accepted connections
 */
void Listener::on_accept(AcceptCallback callback)
{
    if (fd() == kInvalidFd)
    {
        throw std::system_error(EBADF, std::system_category(), "on_accept");
    }

    if (operation_ && operation_->armed())
    {
        throw std::system_error(EALREADY, std::system_category(), "on_accept");
    }

    operation_ = std::make_unique<CallbackAccept>(*loop_, fd(), mode_, std::move(callback));
    operation_->arm();
}

/**
 * Stop the accept and close the FD
 */
void Listener::close()
{
    Operation::stop(std::move(operation_));
    Socket::close();
}

/**
 * Get Protocol of this socket
 */
kagune::Protocol Listener::proto()
{
    return kagune::Protocol::Tcp;
}

/**
 * Get accept mode of this listener
 */
kagune::AcceptMode Listener::mode() const
{
    return mode_;
}
