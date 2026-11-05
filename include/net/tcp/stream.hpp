#pragma once

#include "core/buffer.hpp"
#include "core/loop.hpp"
#include "net/socket.hpp"
#include "net/tcp/recv_operation.hpp"
#include "net/tcp/write_operation.hpp"

#include <memory>
#include <string_view>

namespace kagune::net::tcp
{
    class Stream : public kagune::net::Socket
    {
    public:
        // Take ownership of a connected FD, fixed means that it is a direct descriptor of the loop
        Stream(kagune::Loop &loop, int fd, bool fixed = false);

        // Destructor, stops the operations
        ~Stream() override;

        // Move
        Stream(Stream &&other) noexcept = default;
        Stream &operator=(Stream &&other) noexcept = default;

        // Call the callback for received data, throws std::system_error if the stream is closed or already receiving
        // Multishot keeps calling it until the connection ends, Single calls it once
        void on_recv(RecvCallback callback, kagune::RecvMode mode = kagune::RecvMode::Multishot); // Multi shot as default

        // Write the whole data without copying it, throws std::system_error if the stream is closed
        // Data must stay alive until the callback, it is called once for every write, also after close()
        // Writes are sent in the order of the calls
        void write(std::string_view data, WriteCallback callback = {}, kagune::WriteMode mode = kagune::WriteMode::Normal);

        // Write a received buffer, the stream keeps it alive
        void write(kagune::Buffer buffer, WriteCallback callback = {}, kagune::WriteMode mode = kagune::WriteMode::Normal);

        // Stop the operations and close the FD, unfinished writes fail with ECANCELED
        void close() override;

        kagune::Protocol proto() override;

        // Get the loop of this stream
        kagune::Loop *loop() const;

    private:
        // Add to the write queue
        void enqueue(std::string_view data, kagune::Buffer owner, WriteCallback callback, kagune::WriteMode mode);

        kagune::Loop *loop_;
        bool fixed_;
        std::unique_ptr<detail::RecvOperation> recv_;
        std::unique_ptr<detail::WriteOperation> write_;
    };
} // namespace kagune::net::tcp
