#pragma once

#include "core/buffer.hpp"
#include "core/loop.hpp"
#include "core/operation.hpp"
#include "net/socket.hpp"

#include <cstddef>
#include <deque>
#include <expected>
#include <functional>
#include <memory>
#include <string_view>
#include <system_error>

namespace kagune::net
{
    namespace tcp
    {
        // Received bytes or the reason of the failure, an empty buffer means that the peer closed the connection
        using RecvResult = std::expected<kagune::Buffer, std::error_code>;
        using RecvCallback = std::function<void(RecvResult)>;

        // Count of written bytes or the reason of the failure
        using WriteResult = std::expected<std::size_t, std::error_code>;
        using WriteCallback = std::function<void(WriteResult)>;

        namespace detail
        {
            // Submits recvs and decodes their CQEs, subclasses decide how the result is delivered
            class RecvOperation : public kagune::detail::BufferOperation
            {
            public:
                RecvOperation(kagune::Loop &loop, int fd, kagune::RecvMode mode);

            protected:
                // Called for every result, this object can be destroyed during the call if armed() is false
                virtual void deliver(RecvResult result) = 0;

                void prepare(io_uring_sqe *sqe) override;
                void finish(int res, uint32_t flags) override;

            private:
                kagune::RecvMode mode_;
            };

            // Sends queued writes in order, one SQE at a time
            class WriteOperation : public kagune::detail::Operation
            {
            public:
                WriteOperation(kagune::Loop &loop, int fd);

                // Add to the queue, owner keeps data alive when it comes from a received buffer
                void write(std::string_view data, kagune::Buffer owner, WriteCallback callback, kagune::WriteMode mode);

            protected:
                void prepare(io_uring_sqe *sqe) override;
                void finish(int res, uint32_t flags) override;
                void discard(int res, uint32_t flags) override;

            private:
                struct PendingWrite
                {
                    std::string_view data;
                    kagune::Buffer owner;
                    kagune::WriteMode mode;
                    std::size_t offset;
                    WriteCallback callback;
                };

                // Handle the result of a send
                void advance(int res);

                // Fail everything in the queue, this object can be destroyed during the call
                void fail(int error);

                std::deque<PendingWrite> writes_;
                int sent_; // Result of a zero copy send, it waits for the notification
            };
        } // namespace detail

        class Stream : public kagune::net::Socket
        {
        public:
            // Take ownership of a connected FD
            Stream(kagune::Loop &loop, int fd);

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
            std::unique_ptr<detail::RecvOperation> recv_;
            std::unique_ptr<detail::WriteOperation> write_;
        };

        // Accepted stream or the reason of the failure
        using AcceptResult = std::expected<Stream, std::error_code>;
        using AcceptCallback = std::function<void(AcceptResult)>;

        namespace detail
        {
            // Submits accepts and decodes their CQEs, subclasses decide how the result is delivered
            class AcceptOperation : public kagune::detail::Operation
            {
            public:
                AcceptOperation(kagune::Loop &loop, int fd, kagune::AcceptMode mode);

            protected:
                // Called for every result, this object can be destroyed during the call if armed() is false
                virtual void deliver(AcceptResult result) = 0;

                void prepare(io_uring_sqe *sqe) override;
                void finish(int res, uint32_t flags) override;
                void discard(int res, uint32_t flags) override;

            private:
                kagune::AcceptMode mode_;
            };
        } // namespace detail

        class Listener : public kagune::net::Socket
        {
        public:
            // Listen an port, throws std::system_error on failure
            static Listener listen(kagune::Loop &loop, uint16_t port, kagune::AcceptMode mode = kagune::AcceptMode::Multishot, kagune::PortMode port_mode = kagune::PortMode::Exclusive); // Multi shot and exclusive as default

            // Destructor, stops the accept
            ~Listener() override;

            // Move
            Listener(Listener &&other) noexcept = default;
            Listener &operator=(Listener &&other) noexcept = default;

            // Call the callback for accepted connections, throws std::system_error if the listener is closed or already accepting
            // Multishot keeps calling it until an error, Single calls it once
            void on_accept(AcceptCallback callback);

            // Stop the accept and close the FD
            void close() override;

            kagune::Protocol proto() override;

            // Get accept mode of this listener
            kagune::AcceptMode mode() const;

        private:
            Listener() = default;

            kagune::Loop *loop_ = nullptr;
            kagune::AcceptMode mode_ = kagune::AcceptMode::Multishot;
            std::unique_ptr<detail::AcceptOperation> operation_;
        };
    } // namespace tcp
} // namespace kagune::net
