#include "net/udp/udp_socket.hpp"

#include "core/callback_operation.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cerrno>
#include <system_error>
#include <utility>

/**
 * Usings
 */
using Operation = kagune::detail::Operation;
using UdpSocket = kagune::net::udp::UdpSocket;
using RecvOperation = kagune::net::udp::detail::RecvOperation;
using RecvCallback = kagune::net::udp::RecvCallback;
using RecvResult = kagune::net::udp::RecvResult;
using SendCallback = kagune::net::udp::SendCallback;
using CallbackRecv = kagune::detail::CallbackOperation<RecvOperation, RecvResult>;

/**
 * Bind an port
 */
UdpSocket UdpSocket::bind(kagune::Loop &loop, uint16_t port, kagune::PortMode port_mode)
{
    UdpSocket socket;
    socket.loop_ = &loop;

    // Socket owns the FD from here, so failures below close it
    socket.set_fd(::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (socket.fd() == kInvalidFd)
    {
        throw std::system_error(errno, std::system_category(), "socket");
    }

    int reuse = 1;
    if (port_mode == kagune::PortMode::Shared &&
        ::setsockopt(socket.fd(), SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse)) < 0)
    {
        throw std::system_error(errno, std::system_category(), "setsockopt");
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

    recv_ = std::make_unique<CallbackRecv>(std::move(callback), *loop_, fd(), mode);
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
