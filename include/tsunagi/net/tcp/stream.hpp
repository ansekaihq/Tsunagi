#pragma once

#include "tsunagi/core/buffer.hpp"
#include "tsunagi/core/loop.hpp"
#include "tsunagi/core/write_budget.hpp"
#include "tsunagi/net/socket.hpp"
#include "tsunagi/net/tcp/recv_operation.hpp"
#include "tsunagi/net/tcp/write_operation.hpp"

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace tsunagi::net::tcp
{
    class Stream : public tsunagi::net::Socket
    {
    public:
        // Take ownership of a connected FD, fixed means that it is a direct descriptor of the loop
        Stream(tsunagi::Loop &loop, int fd, bool fixed = false);

        // Destructor, stops the operations
        ~Stream() override;

        // Move
        Stream(Stream &&other) noexcept = default;
        Stream &operator=(Stream &&other) noexcept = default;

        // Call the callback for received data, throws std::system_error if the stream is closed or already receiving
        // Multishot keeps calling it until the connection ends, Single calls it once
        void on_recv(RecvCallback callback, tsunagi::RecvMode mode = tsunagi::RecvMode::Multishot); // Multi shot as default

        // Stop receiving for a while, the bytes wait in the kernel and the window of TCP slows the peer down
        // A result that is already on its way still reaches the callback
        void pause_recv();

        // Receive again after pause_recv
        void resume_recv();

        // Is receiving paused
        bool recv_paused() const;

        // Write the whole data without copying it, throws std::system_error if the stream is closed
        // Data must stay alive until the callback, it is called once for every write, also after close()
        // Writes are sent in the order of the calls
        void write(std::string_view data, WriteCallback callback = {}, tsunagi::WriteMode mode = tsunagi::WriteMode::Normal);

        // Write a received buffer, the stream keeps it alive
        void write(tsunagi::Buffer buffer, WriteCallback callback = {}, tsunagi::WriteMode mode = tsunagi::WriteMode::Normal);

        // Write a buffer from Loop::allocate(), the stream keeps it alive
        void write(tsunagi::WriteBuffer buffer, WriteCallback callback = {}, tsunagi::WriteMode mode = tsunagi::WriteMode::Normal);

        // Send a part of a file without loading it, the file must stay open until the callback
        // It takes its turn in the queue of writes
        void send_file(int file_fd, std::size_t offset, std::size_t size, WriteCallback callback = {});

        // Open a file and send all of it, throws std::system_error if it can't be opened
        void send_file(const std::string &path, WriteCallback callback = {});

        // Finish everything in the queue and tell the peer that no more data will come
        // Receiving continues, the callback is the moment to close the stream
        void shutdown(WriteCallback callback = {});

        // Stop the operations and close the FD, unfinished writes fail with ECANCELED
        void close() override;

        // Get count of bytes that wait in the queue of writes
        std::size_t pending_bytes() const;

        // Is the queue below the limits, writing more is possible but the user should wait for on_drain
        bool writable() const;

        // Set the limits of the queue for writable() and on_drain()
        void set_write_limits(std::size_t high, std::size_t low);

        // Call the function when a full queue drops to the low limit
        void on_drain(tsunagi::DrainCallback callback);

        tsunagi::Protocol proto() override;

        // Get the loop of this stream
        tsunagi::Loop *loop() const;

    private:
        // Get the operation of writes, throws std::system_error if the stream is closed
        detail::WriteOperation &write_operation(const char *name);

        tsunagi::Loop *loop_;
        bool fixed_;
        std::unique_ptr<detail::RecvOperation> recv_;
        std::unique_ptr<detail::WriteOperation> write_;
    };
} // namespace tsunagi::net::tcp
