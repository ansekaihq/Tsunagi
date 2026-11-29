#include "tsunagi/net/tcp/stream.hpp"

#include "tsunagi/core/callback_operation.hpp"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>
#include <utility>

/**
 * Usings
 */
using Socket = tsunagi::net::Socket;
using Stream = tsunagi::net::tcp::Stream;
using Operation = tsunagi::detail::Operation;
using RecvOperation = tsunagi::net::tcp::detail::RecvOperation;
using RecvCallback = tsunagi::net::tcp::RecvCallback;
using RecvResult = tsunagi::net::tcp::RecvResult;
using WriteCallback = tsunagi::net::tcp::WriteCallback;
using CallbackRecv = tsunagi::detail::CallbackOperation<RecvOperation, RecvResult>;

Stream::Stream(tsunagi::Loop &loop, int fd, bool fixed) : loop_(&loop), fixed_(fixed)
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
void Stream::on_recv(RecvCallback callback, tsunagi::RecvMode mode)
{
    if (fd() == kInvalidFd)
    {
        throw std::system_error(EBADF, std::system_category(), "on_recv");
    }

    if (recv_ && recv_->active())
    {
        throw std::system_error(EALREADY, std::system_category(), "on_recv");
    }

    recv_ = std::make_unique<CallbackRecv>(std::move(callback), *loop_, fd(), fixed_, mode);
    recv_->arm();
}

/**
 * Stop receiving for a while
 */
void Stream::pause_recv()
{
    if (recv_)
    {
        recv_->pause();
    }
}

/**
 * Receive again
 */
void Stream::resume_recv()
{
    if (recv_)
    {
        recv_->unpause();
    }
}

bool Stream::recv_paused() const
{
    return recv_ && recv_->paused();
}

/**
 * Write the whole data
 */
void Stream::write(std::string_view data, WriteCallback callback, tsunagi::WriteMode mode)
{
    write_operation("write").write(data, tsunagi::Buffer(), std::move(callback), mode);
}

void Stream::write(tsunagi::Buffer buffer, WriteCallback callback, tsunagi::WriteMode mode)
{
    std::string_view data = buffer.data();
    write_operation("write").write(data, std::move(buffer), std::move(callback), mode);
}

void Stream::write(tsunagi::WriteBuffer buffer, WriteCallback callback, tsunagi::WriteMode mode)
{
    write_operation("write").write(std::move(buffer), std::move(callback), mode);
}

/**
 * Send a part of a file
 */
void Stream::send_file(int file_fd, std::size_t offset, std::size_t size, WriteCallback callback)
{
    write_operation("send_file").send_file(file_fd, false, offset, size, std::move(callback));
}

void Stream::send_file(const std::string &path, WriteCallback callback)
{
    auto &operation = write_operation("send_file");

    int file_fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (file_fd < 0)
    {
        throw std::system_error(errno, std::system_category(), "open");
    }

    struct stat status;
    if (::fstat(file_fd, &status) < 0)
    {
        int error = errno;
        ::close(file_fd);
        throw std::system_error(error, std::system_category(), "fstat");
    }

    operation.send_file(file_fd, true, 0, status.st_size, std::move(callback));
}

/**
 * Finish the queue and end the writes
 */
void Stream::shutdown(WriteCallback callback)
{
    write_operation("shutdown").shutdown(std::move(callback));
}

/**
 * Get the operation of writes
 */
tsunagi::net::tcp::detail::WriteOperation &Stream::write_operation(const char *name)
{
    if (fd() == kInvalidFd)
    {
        throw std::system_error(EBADF, std::system_category(), name);
    }

    if (!write_)
    {
        write_ = std::make_unique<detail::WriteOperation>(*loop_, fd(), fixed_);
    }

    return *write_;
}

/**
 * Queue of writes
 */
std::size_t Stream::pending_bytes() const
{
    return write_ ? write_->budget().pending() : 0;
}

bool Stream::writable() const
{
    return !write_ || write_->budget().writable();
}

void Stream::set_write_limits(std::size_t high, std::size_t low)
{
    write_operation("set_write_limits").budget().set_limits(high, low);
}

void Stream::on_drain(tsunagi::DrainCallback callback)
{
    write_operation("on_drain").budget().on_drain(std::move(callback));
}

/**
 * Stop the operations and close the FD
 */
void Stream::close()
{
    // A zero copy send cut short keeps its pages in the socket until a peer that stopped reading takes them, which can be never
    // A reset drops them now, the write already fails with ECANCELED so nothing the user waits for is lost
    bool reset = write_ && write_->zero_copy_in_flight();
    bool queued = (recv_ && recv_->armed()) || (write_ && write_->armed());

    Operation::stop(std::move(recv_));
    Operation::stop(std::move(write_));

    if (fixed_ && fd() != kInvalidFd)
    {
        loop_->close_fixed(release_fd(), reset);
        return;
    }

    if (fd() == kInvalidFd)
    {
        return;
    }

    if (reset)
    {
        linger abort{1, 0};

        ::setsockopt(fd(), SOL_SOCKET, SO_LINGER, &abort, sizeof(abort));
    }

    // After the cancels above, so no operation of this stream can reach a socket that takes its number next
    if (queued)
    {
        loop_->close_fd(release_fd());
        return;
    }

    Socket::close();
}

/**
 * Get Protocol of this socket
 */
tsunagi::Protocol Stream::proto()
{
    return tsunagi::Protocol::Tcp;
}

/**
 * Get the loop of this stream
 */
tsunagi::Loop *Stream::loop() const
{
    return loop_;
}
