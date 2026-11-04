#include "net/tcp.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <utility>

/**
 * Usings
 */
using Socket = kagune::net::Socket;

using Listener = kagune::net::tcp::Listener;
using Stream = kagune::net::tcp::Stream;
using AcceptOperation = kagune::net::tcp::detail::AcceptOperation;
using AcceptCallback = kagune::net::tcp::AcceptCallback;
using AcceptResult = kagune::net::tcp::AcceptResult;

/**
 * Constants
 */
constexpr int kDefaultBacklog = SOMAXCONN;

namespace
{
    // Delivers accept results to a callback
    class CallbackAccept : public AcceptOperation
    {
    public:
        CallbackAccept(kagune::Loop &loop, int fd, kagune::AcceptMode mode, AcceptCallback callback)
            : AcceptOperation(loop, fd, mode), callback_(std::move(callback))
        {
        }

    protected:
        void deliver(AcceptResult result) override
        {
            if (armed())
            {
                callback_(std::move(result));
                return;
            }

            // Listener can destroy this object from the callback, so it can't run from the member
            auto callback = std::move(callback_);
            callback(std::move(result));
        }

    private:
        AcceptCallback callback_;
    };
} // namespace

Stream::Stream(kagune::Loop &loop, int fd) : loop_(&loop)
{
    set_fd(fd);
}

/**
 * Get Protocol of this socket
 */
kagune::Protocol Stream::proto()
{
    return kagune::Protocol::Tcp;
}

/**
 * Get the loop of this stream
 */
kagune::Loop *Stream::loop() const
{
    return loop_;
}

AcceptOperation::AcceptOperation(kagune::Loop &loop, int fd, kagune::AcceptMode mode)
    : loop_(&loop), fd_(fd), mode_(mode), armed_(false), cancelled_(false)
{
}

/**
 * Submit the accept
 */
void AcceptOperation::arm()
{
    io_uring_sqe *sqe = loop_->get_sqe(this);

    if (mode_ == kagune::AcceptMode::Multishot)
    {
        io_uring_prep_multishot_accept(sqe, fd_, nullptr, nullptr, SOCK_CLOEXEC);
    }
    else
    {
        io_uring_prep_accept(sqe, fd_, nullptr, nullptr, SOCK_CLOEXEC);
    }

    armed_ = true;
}

/**
 * Is there an accept in the kernel
 */
bool AcceptOperation::armed() const
{
    return armed_;
}

/**
 * Stop the accept
 */
void AcceptOperation::cancel()
{
    cancelled_ = true;
    loop_->cancel(this);
}

/**
 * Decode the CQE
 */
void AcceptOperation::complete(int res, uint32_t flags)
{
    if (!(flags & IORING_CQE_F_MORE))
    {
        armed_ = false;
    }

    // Nobody is waiting for this connection anymore
    if (cancelled_)
    {
        if (res >= 0)
        {
            ::close(res);
        }

        if (!armed_)
        {
            loop_->release(this);
        }

        return;
    }

    // Kernel can end a multi shot accept at any time, keep accepting if the listener is still fine
    if (!armed_ && mode_ == kagune::AcceptMode::Multishot && (res >= 0 || res == -ECONNABORTED))
    {
        arm();
    }

    if (res < 0)
    {
        deliver(std::unexpected(std::error_code(-res, std::system_category())));
    }
    else
    {
        deliver(Stream(*loop_, res));
    }
}

/**
 * Listen an port
 */
Listener Listener::listen(kagune::Loop &loop, uint16_t port, kagune::AcceptMode mode)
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

    operation_ = std::make_unique<CallbackAccept>(*loop_, fd(), mode_, std::move(callback));
    operation_->arm();
}

/**
 * Stop the accept and close the FD
 */
void Listener::close()
{
    // Kernel still has the operation, the loop keeps it until its last CQE
    if (operation_ && operation_->armed())
    {
        operation_->cancel();
        loop_->retire(std::move(operation_));
    }

    operation_.reset();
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
