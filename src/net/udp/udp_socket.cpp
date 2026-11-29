#include "tsunagi/net/udp/udp_socket.hpp"

#include "tsunagi/core/callback_operation.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cerrno>
#include <system_error>
#include <utility>

/**
 * Usings
 */
using Operation = tsunagi::detail::Operation;
using UdpSocket = tsunagi::net::udp::UdpSocket;
using RecvOperation = tsunagi::net::udp::detail::RecvOperation;
using RecvCallback = tsunagi::net::udp::RecvCallback;
using RecvResult = tsunagi::net::udp::RecvResult;
using SendCallback = tsunagi::net::udp::SendCallback;
using CallbackRecv = tsunagi::detail::CallbackOperation<RecvOperation, RecvResult>;

/**
 * Bind an port
 */
UdpSocket UdpSocket::bind(tsunagi::Loop &loop, uint16_t port, const tsunagi::BindOptions &options)
{
    return open(loop, tsunagi::net::Address::any(options.ip_mode, port), options);
}

UdpSocket UdpSocket::bind(tsunagi::Loop &loop, std::string_view ip, uint16_t port, const tsunagi::BindOptions &options)
{
    return open(loop, tsunagi::net::Address(ip, port), options);
}

/**
 * Create the socket
 */
UdpSocket UdpSocket::open(tsunagi::Loop &loop, const tsunagi::net::Address &address, const tsunagi::BindOptions &options)
{
    auto set_option = [](int fd, int level, int name, int value)
    {
        if (::setsockopt(fd, level, name, &value, sizeof(value)) < 0)
        {
            throw std::system_error(errno, std::system_category(), "setsockopt");
        }
    };

    UdpSocket socket;
    socket.loop_ = &loop;

    // Socket owns the FD from here, so failures below close it
    socket.set_fd(::socket(address.native()->sa_family, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (socket.fd() == kInvalidFd)
    {
        throw std::system_error(errno, std::system_category(), "socket");
    }

    if (address.v6())
    {
        set_option(socket.fd(), IPPROTO_IPV6, IPV6_V6ONLY, options.ip_mode != tsunagi::IpMode::Dual);
    }

    if (options.port_mode == tsunagi::PortMode::Shared)
    {
        set_option(socket.fd(), SOL_SOCKET, SO_REUSEPORT, 1);
    }

    if (::bind(socket.fd(), address.native(), address.size()) < 0)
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
void UdpSocket::on_recv(RecvCallback callback, tsunagi::RecvMode mode)
{
    if (fd() == kInvalidFd)
    {
        throw std::system_error(EBADF, std::system_category(), "on_recv");
    }

    if (recv_ && recv_->active())
    {
        throw std::system_error(EALREADY, std::system_category(), "on_recv");
    }

    // Multi shot needs its header at the start of a buffer, an incremental buffer can't give that
    if (mode == tsunagi::RecvMode::Multishot && loop_->options().buffer_mode == tsunagi::BufferMode::Incremental)
    {
        throw std::system_error(ENOTSUP, std::system_category(), "on_recv");
    }

    recv_ = std::make_unique<CallbackRecv>(std::move(callback), *loop_, fd(), mode);
    recv_->arm();
}

/**
 * Send a packet
 */
void UdpSocket::send_to(std::string_view data, const tsunagi::net::Address &to, SendCallback callback, tsunagi::WriteMode mode)
{
    send_operation("send_to").send(data, tsunagi::Buffer(), to, std::move(callback), mode);
}

void UdpSocket::send_to(tsunagi::Buffer buffer, const tsunagi::net::Address &to, SendCallback callback, tsunagi::WriteMode mode)
{
    std::string_view data = buffer.data();
    send_operation("send_to").send(data, std::move(buffer), to, std::move(callback), mode);
}

void UdpSocket::send_to(tsunagi::WriteBuffer buffer, const tsunagi::net::Address &to, SendCallback callback, tsunagi::WriteMode mode)
{
    send_operation("send_to").send(std::move(buffer), to, std::move(callback), mode);
}

/**
 * Get the operation of sends
 */
tsunagi::net::udp::detail::SendOperation &UdpSocket::send_operation(const char *name)
{
    if (fd() == kInvalidFd)
    {
        throw std::system_error(EBADF, std::system_category(), name);
    }

    if (!send_)
    {
        send_ = std::make_unique<detail::SendOperation>(*loop_, fd());
    }

    return *send_;
}

/**
 * Queue of sends
 */
std::size_t UdpSocket::pending_bytes() const
{
    return send_ ? send_->budget().pending() : 0;
}

bool UdpSocket::writable() const
{
    return !send_ || send_->budget().writable();
}

void UdpSocket::set_write_limits(std::size_t high, std::size_t low)
{
    send_operation("set_write_limits").budget().set_limits(high, low);
}

void UdpSocket::on_drain(tsunagi::DrainCallback callback)
{
    send_operation("on_drain").budget().on_drain(std::move(callback));
}

/**
 * Stop the operations and close the FD
 */
void UdpSocket::close()
{
    bool queued = (recv_ && recv_->armed()) || (send_ && send_->armed());

    Operation::stop(std::move(recv_));
    Operation::stop(std::move(send_));

    // After the cancels above, so no operation of this socket can reach one that takes its number next
    if (queued && loop_ != nullptr && fd() != kInvalidFd)
    {
        loop_->close_fd(release_fd());
        return;
    }

    Socket::close();
}

/**
 * Get Protocol of this socket
 */
tsunagi::Protocol UdpSocket::proto()
{
    return tsunagi::Protocol::Udp;
}
