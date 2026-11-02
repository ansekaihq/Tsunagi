#include "net/tcp.hpp"

/**
 * Usings
 */
using Socket = kagune::net::Socket;

using Listener = kagune::net::tcp::Listener;
using Stream = kagune::net::tcp::Stream;

/**
 * Get Protocol of this socket
 */
kagune::Protocol Listener::proto()
{
    return kagune::Protocol::Tcp;
}