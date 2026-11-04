#include "net/udp.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cerrno>
#include <system_error>

/**
 * Usings
 */
using UdpSocket = kagune::net::udp::UdpSocket;

/**
 * Bind an port
 */
UdpSocket UdpSocket::bind(uint16_t port)
{
    UdpSocket socket;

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

/**
 * Get Protocol of this socket
 */
kagune::Protocol UdpSocket::proto()
{
    return kagune::Protocol::Udp;
}
