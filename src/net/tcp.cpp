#include "net/tcp.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cerrno>
#include <system_error>

/**
 * Usings
 */
using Socket = kagune::net::Socket;

using Listener = kagune::net::tcp::Listener;
using Stream = kagune::net::tcp::Stream;

/**
 * Constants
 */
constexpr int kDefaultBacklog = SOMAXCONN;

/**
 * Listen an port
 */
Listener Listener::listen(uint16_t port, kagune::AcceptMode mode)
{
    Listener listener;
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

/**
 * Get Protocol of this socket
 */
kagune::Protocol Stream::proto()
{
    return kagune::Protocol::Tcp;
}
