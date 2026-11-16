#include "tsunagi/net/socket.hpp"

#include <unistd.h>

#include <utility>

/**
 * Usings
 */
using Socket = tsunagi::net::Socket;

Socket::Socket() : fd_(kInvalidFd)
{
}

Socket::~Socket()
{
    close();
}

/**
 * Move
 */
Socket::Socket(Socket &&other) noexcept : fd_(std::exchange(other.fd_, kInvalidFd))
{
}

Socket &Socket::operator=(Socket &&other) noexcept
{
    if (this != &other)
    {
        close();
        fd_ = std::exchange(other.fd_, kInvalidFd);
    }

    return *this;
}

/**
 * Get & Set FD
 */
int Socket::fd() const { return fd_; }

void Socket::set_fd(int fd)
{
    if (fd == fd_)
    {
        return;
    }

    close();
    fd_ = fd;
}

/**
 * Give up the ownership of the FD
 */
int Socket::release_fd()
{
    return std::exchange(fd_, kInvalidFd);
}

/**
 * Close the FD
 */
void Socket::close()
{
    if (fd_ != kInvalidFd)
    {
        ::close(fd_);
        fd_ = kInvalidFd;
    }
}
