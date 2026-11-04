#include "net/socket.hpp"

#include <unistd.h>

#include <utility>

/**
 * Usings
 */
using Socket = kagune::net::Socket;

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
