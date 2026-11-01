#include "net/tcp.hpp"

/**
 * Usings
 */
using Socket = kagune::net::Socket;

using Listener = kagune::net::tcp::Listener;
using Stream = kagune::net::tcp::Stream;

/**
 * Listen an port
 */
Listener Listener::listen(uint16_t port, kagune::AcceptMode mode)
{
}

/**
 * Get Protocol of this socket
 */
kagune::Protocol Listener::proto()
{
    return kagune::Protocol::Tcp;
}