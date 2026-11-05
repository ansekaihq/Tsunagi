#include "net/tcp/stream.hpp"

#include "core/callback_operation.hpp"

#include <cerrno>
#include <utility>

/**
 * Usings
 */
using Socket = kagune::net::Socket;
using Stream = kagune::net::tcp::Stream;
using Operation = kagune::detail::Operation;
using RecvOperation = kagune::net::tcp::detail::RecvOperation;
using RecvCallback = kagune::net::tcp::RecvCallback;
using RecvResult = kagune::net::tcp::RecvResult;
using WriteCallback = kagune::net::tcp::WriteCallback;
using CallbackRecv = kagune::detail::CallbackOperation<RecvOperation, RecvResult>;

Stream::Stream(kagune::Loop &loop, int fd, bool fixed) : loop_(&loop), fixed_(fixed)
{
    set_fd(fd);
}

Stream::~Stream()
{
    close();
}

/**
 * Call the callback for received data
 */
void Stream::on_recv(RecvCallback callback, kagune::RecvMode mode)
{
    if (fd() == kInvalidFd)
    {
        throw std::system_error(EBADF, std::system_category(), "on_recv");
    }

    if (recv_ && (recv_->armed() || recv_->parked()))
    {
        throw std::system_error(EALREADY, std::system_category(), "on_recv");
    }

    recv_ = std::make_unique<CallbackRecv>(std::move(callback), *loop_, fd(), fixed_, mode);
    recv_->arm();
}

/**
 * Write the whole data
 */
void Stream::write(std::string_view data, WriteCallback callback, kagune::WriteMode mode)
{
    enqueue(data, kagune::Buffer(), std::move(callback), mode);
}

void Stream::write(kagune::Buffer buffer, WriteCallback callback, kagune::WriteMode mode)
{
    std::string_view data = buffer.data();
    enqueue(data, std::move(buffer), std::move(callback), mode);
}

/**
 * Add to the write queue
 */
void Stream::enqueue(std::string_view data, kagune::Buffer owner, WriteCallback callback, kagune::WriteMode mode)
{
    if (fd() == kInvalidFd)
    {
        throw std::system_error(EBADF, std::system_category(), "write");
    }

    if (!write_)
    {
        write_ = std::make_unique<detail::WriteOperation>(*loop_, fd(), fixed_);
    }

    write_->write(data, std::move(owner), std::move(callback), mode);
}

/**
 * Stop the operations and close the FD
 */
void Stream::close()
{
    Operation::stop(std::move(recv_));
    Operation::stop(std::move(write_));

    if (fixed_ && fd() != kInvalidFd)
    {
        loop_->close_fixed(release_fd());
        return;
    }

    Socket::close();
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
