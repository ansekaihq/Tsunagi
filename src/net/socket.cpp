#include "net/socket.hpp"

/**
 * Usings
 */
using Socket = kagune::net::Socket;

Socket::Socket()
{
}

/**
 * Get & Set FD
 */
uint16_t Socket::fd() { return fd_; };
void Socket::set_fd(uint16_t fd) { fd_ = fd; };