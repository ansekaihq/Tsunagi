#include "net/tcp/listener.hpp"

#include "core/callback_operation.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#include <cerrno>
#include <system_error>
#include <utility>

/**
 * Usings
 */
using Socket = kagune::net::Socket;
using Listener = kagune::net::tcp::Listener;
using Operation = kagune::detail::Operation;
using AcceptOperation = kagune::net::tcp::detail::AcceptOperation;
using AcceptCallback = kagune::net::tcp::AcceptCallback;
using AcceptResult = kagune::net::tcp::AcceptResult;
using CallbackAccept = kagune::detail::CallbackOperation<AcceptOperation, AcceptResult>;

/**
 * Constants
 */
constexpr int kDefaultBacklog = SOMAXCONN;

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

    operation_ = std::make_unique<CallbackAccept>(std::move(callback), *loop_, fd(), mode_);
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
