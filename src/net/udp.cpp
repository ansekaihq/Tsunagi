#include "net/udp.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>

#include <cerrno>
#include <cstring>
#include <utility>

/**
 * Usings
 */
using Operation = kagune::detail::Operation;

using UdpSocket = kagune::net::udp::UdpSocket;
using Datagram = kagune::net::udp::Datagram;
using RecvOperation = kagune::net::udp::detail::RecvOperation;
using RecvCallback = kagune::net::udp::RecvCallback;
using RecvResult = kagune::net::udp::RecvResult;
using SendOperation = kagune::net::udp::detail::SendOperation;
using SendCallback = kagune::net::udp::SendCallback;

namespace
{
    // Delivers recv results to a callback
    class CallbackRecv : public RecvOperation
    {
    public:
        CallbackRecv(kagune::Loop &loop, int fd, kagune::RecvMode mode, RecvCallback callback)
            : RecvOperation(loop, fd, mode), callback_(std::move(callback))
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

            // Socket can destroy this object from the callback, so it can't run from the member
            auto callback = std::move(callback_);
            callback(std::move(result));
        }

    private:
        RecvCallback callback_;
    };
} // namespace

RecvOperation::RecvOperation(kagune::Loop &loop, int fd, kagune::RecvMode mode)
    : BufferOperation(loop, fd), mode_(mode), msg_{}, from_{}
{
    msg_.msg_namelen = sizeof(from_);

    // Multi shot writes the address to the buffer, it only needs the size
    if (mode_ == kagune::RecvMode::Single)
    {
        msg_.msg_name = &from_;
    }
}

/**
 * Fill the SQE
 */
void RecvOperation::prepare(io_uring_sqe *sqe)
{
    if (mode_ == kagune::RecvMode::Multishot)
    {
        io_uring_prep_recvmsg_multishot(sqe, fd(), &msg_, 0);
    }
    else
    {
        io_uring_prep_recvmsg(sqe, fd(), &msg_, 0);
    }

    sqe->flags |= IOSQE_BUFFER_SELECT;
    sqe->buf_group = loop().buffers().group();
}

/**
 * Decode the CQE
 */
void RecvOperation::finish(int res, uint32_t flags)
{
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

    auto id = static_cast<uint16_t>(flags >> IORING_CQE_BUFFER_SHIFT);
    Datagram datagram = mode_ == kagune::RecvMode::Multishot ? decode_multishot(res, id, flags) : decode_single(res, id, flags);

    // Kernel can end a multi shot recv at any time
    if (!armed() && mode_ == kagune::RecvMode::Multishot)
    {
        arm();
    }

    deliver(std::move(datagram));
}

/**
 * Multi shot puts a header and the address before the payload
 */
Datagram RecvOperation::decode_multishot(int res, uint16_t id, uint32_t flags)
{
    auto &buffers = loop().buffers();
    char *memory = buffers.cursor(id);

    io_uring_recvmsg_out *out = io_uring_recvmsg_validate(memory, res, &msg_);
    auto *payload = static_cast<char *>(io_uring_recvmsg_payload(out, &msg_));

    sockaddr_in from{};
    std::memcpy(&from, io_uring_recvmsg_name(out), sizeof(from));

    return {buffers.take(id, res, flags, payload - memory, io_uring_recvmsg_payload_length(out, res, &msg_)),
            kagune::net::Address(from),
            (out->flags & MSG_TRUNC) != 0};
}

/**
 * Single shot puts only the payload to the buffer and the rest to the msghdr
 */
Datagram RecvOperation::decode_single(int res, uint16_t id, uint32_t flags)
{
    return {loop().buffers().take(id, res, flags), kagune::net::Address(from_), (msg_.msg_flags & MSG_TRUNC) != 0};
}

SendOperation::SendOperation(kagune::Loop &loop, int fd) : Operation(loop, fd), sent_(0)
{
}

/**
 * Add to the queue
 */
void SendOperation::send(std::string_view data, kagune::Buffer owner, const kagune::net::Address &to, SendCallback callback, kagune::WriteMode mode)
{
    sends_.push_back({data, std::move(owner), to, mode, std::move(callback)});

    if (!armed())
    {
        arm();
    }
}

/**
 * Fill the SQE
 */
void SendOperation::prepare(io_uring_sqe *sqe)
{
    const PendingSend &pending = sends_.front();
    auto *addr = reinterpret_cast<const sockaddr *>(&pending.to.native());
    auto &buffers = loop().buffers();

    switch (pending.mode)
    {
    case kagune::WriteMode::ZctxFixed:
        // Only the registered memory has an index, the rest pins its pages like Zctx
        if (buffers.registered() && buffers.contains(pending.data))
        {
            io_uring_prep_send_zc_fixed(sqe, fd(), pending.data.data(), pending.data.size(), MSG_NOSIGNAL, 0, 0);
            io_uring_prep_send_set_addr(sqe, addr, sizeof(sockaddr_in));
            break;
        }
        [[fallthrough]];
    case kagune::WriteMode::Zctx:
        io_uring_prep_send_zc(sqe, fd(), pending.data.data(), pending.data.size(), MSG_NOSIGNAL, 0);
        io_uring_prep_send_set_addr(sqe, addr, sizeof(sockaddr_in));
        break;
    case kagune::WriteMode::Normal:
    case kagune::WriteMode::Coalesced:
        io_uring_prep_sendto(sqe, fd(), pending.data.data(), pending.data.size(), MSG_NOSIGNAL, addr, sizeof(sockaddr_in));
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

    advance((flags & IORING_CQE_F_NOTIF) ? sent_ : res);
}

/**
 * Handle the result of a send
 */
void SendOperation::advance(int res)
{
    auto done = std::move(sends_.front());
    sends_.pop_front();

    if (!sends_.empty())
    {
        arm();
    }

    if (!done.callback)
    {
        return;
    }

    // Socket can destroy this object from the callback, nothing can run after it
    if (res < 0)
    {
        done.callback(std::unexpected(std::error_code(-res, std::system_category())));
    }
    else
    {
        done.callback(static_cast<std::size_t>(res));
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

    for (auto &pending : failed)
    {
        if (pending.callback)
        {
            pending.callback(std::unexpected(std::error_code(ECANCELED, std::system_category())));
        }
    }
}

/**
 * Bind an port
 */
UdpSocket UdpSocket::bind(kagune::Loop &loop, uint16_t port)
{
    UdpSocket socket;
    socket.loop_ = &loop;

    // Socket owns the FD from here, so failures below close it
    socket.set_fd(::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (socket.fd() == kInvalidFd)
    {
        throw std::system_error(errno, std::system_category(), "socket");
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (::bind(socket.fd(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0)
    {
        throw std::system_error(errno, std::system_category(), "bind");
    }

    return socket;
}

UdpSocket::~UdpSocket()
{
    close();
}

/**
 * Call the callback for received packets
 */
void UdpSocket::on_recv(RecvCallback callback, kagune::RecvMode mode)
{
    if (fd() == kInvalidFd)
    {
        throw std::system_error(EBADF, std::system_category(), "on_recv");
    }

    if (recv_ && (recv_->armed() || recv_->parked()))
    {
        throw std::system_error(EALREADY, std::system_category(), "on_recv");
    }

    // Multi shot needs its header at the start of a buffer, an incremental buffer can't give that
    if (mode == kagune::RecvMode::Multishot && loop_->options().buffer_mode == kagune::BufferMode::Incremental)
    {
        throw std::system_error(ENOTSUP, std::system_category(), "on_recv");
    }

    recv_ = std::make_unique<CallbackRecv>(*loop_, fd(), mode, std::move(callback));
    recv_->arm();
}

/**
 * Send a packet
 */
void UdpSocket::send_to(std::string_view data, const kagune::net::Address &to, SendCallback callback, kagune::WriteMode mode)
{
    enqueue(data, kagune::Buffer(), to, std::move(callback), mode);
}

void UdpSocket::send_to(kagune::Buffer buffer, const kagune::net::Address &to, SendCallback callback, kagune::WriteMode mode)
{
    std::string_view data = buffer.data();
    enqueue(data, std::move(buffer), to, std::move(callback), mode);
}

/**
 * Add to the send queue
 */
void UdpSocket::enqueue(std::string_view data, kagune::Buffer owner, const kagune::net::Address &to, SendCallback callback, kagune::WriteMode mode)
{
    if (fd() == kInvalidFd)
    {
        throw std::system_error(EBADF, std::system_category(), "send_to");
    }

    if (!send_)
    {
        send_ = std::make_unique<detail::SendOperation>(*loop_, fd());
    }

    send_->send(data, std::move(owner), to, std::move(callback), mode);
}

/**
 * Stop the operations and close the FD
 */
void UdpSocket::close()
{
    Operation::stop(std::move(recv_));
    Operation::stop(std::move(send_));
    Socket::close();
}

/**
 * Get Protocol of this socket
 */
kagune::Protocol UdpSocket::proto()
{
    return kagune::Protocol::Udp;
}
