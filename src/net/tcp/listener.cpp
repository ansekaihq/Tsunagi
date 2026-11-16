#include "tsunagi/net/tcp/listener.hpp"

#include "tsunagi/core/callback_operation.hpp"

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#include <cerrno>
#include <system_error>
#include <utility>

/**
 * Usings
 */
using Socket = tsunagi::net::Socket;
using Listener = tsunagi::net::tcp::Listener;
using Operation = tsunagi::detail::Operation;
using AcceptOperation = tsunagi::net::tcp::detail::AcceptOperation;
using AcceptCallback = tsunagi::net::tcp::AcceptCallback;
using AcceptResult = tsunagi::net::tcp::AcceptResult;
using CallbackAccept = tsunagi::detail::CallbackOperation<AcceptOperation, AcceptResult>;

/**
 * Listen an port
 */
Listener Listener::listen(tsunagi::Loop &loop, uint16_t port, const tsunagi::ListenOptions &options)
{
    return open(loop, tsunagi::net::Address::any(options.ip_mode, port), options);
}

Listener Listener::listen(tsunagi::Loop &loop, std::string_view ip, uint16_t port, const tsunagi::ListenOptions &options)
{
    return open(loop, tsunagi::net::Address(ip, port), options);
}

/**
 * Create the socket
 */
Listener Listener::open(tsunagi::Loop &loop, const tsunagi::net::Address &address, const tsunagi::ListenOptions &options)
{
    auto set_option = [](int fd, int level, int name, int value)
    {
        if (::setsockopt(fd, level, name, &value, sizeof(value)) < 0)
        {
            throw std::system_error(errno, std::system_category(), "setsockopt");
        }
    };

    Listener listener;
    listener.loop_ = &loop;
    listener.mode_ = options.accept_mode;

    // Listener owns the FD from here, so failures below close it
    listener.set_fd(::socket(address.native()->sa_family, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (listener.fd() == kInvalidFd)
    {
        throw std::system_error(errno, std::system_category(), "socket");
    }

    if (address.v6())
    {
        set_option(listener.fd(), IPPROTO_IPV6, IPV6_V6ONLY, options.ip_mode != tsunagi::IpMode::Dual);
    }

    // Allow restarting on a port that is still in TIME_WAIT
    set_option(listener.fd(), SOL_SOCKET, SO_REUSEADDR, 1);

    // Accepted streams get these from the listener
    set_option(listener.fd(), IPPROTO_TCP, TCP_NODELAY, 1);

    if (options.keep_alive_mode == tsunagi::KeepAliveMode::On)
    {
        set_option(listener.fd(), SOL_SOCKET, SO_KEEPALIVE, 1);
        set_option(listener.fd(), IPPROTO_TCP, TCP_KEEPIDLE, options.keep_alive_idle);
        set_option(listener.fd(), IPPROTO_TCP, TCP_KEEPINTVL, options.keep_alive_interval);
        set_option(listener.fd(), IPPROTO_TCP, TCP_KEEPCNT, options.keep_alive_count);
    }

    if (options.port_mode == tsunagi::PortMode::Shared)
    {
        set_option(listener.fd(), SOL_SOCKET, SO_REUSEPORT, 1);
    }

    if (::bind(listener.fd(), address.native(), address.size()) < 0)
    {
        throw std::system_error(errno, std::system_category(), "bind");
    }

    if (::listen(listener.fd(), options.backlog) < 0)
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

    if (operation_ && operation_->active())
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
tsunagi::Protocol Listener::proto()
{
    return tsunagi::Protocol::Tcp;
}

/**
 * Get accept mode of this listener
 */
tsunagi::AcceptMode Listener::mode() const
{
    return mode_;
}
