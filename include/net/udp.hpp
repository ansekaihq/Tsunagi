#pragma once

#include "core/buffer.hpp"
#include "core/loop.hpp"
#include "core/operation.hpp"
#include "net/address.hpp"
#include "net/socket.hpp"

#include <sys/socket.h>

#include <cstddef>
#include <deque>
#include <expected>
#include <functional>
#include <memory>
#include <string_view>
#include <system_error>

namespace kagune::net
{
    namespace udp
    {
        // A received packet
        struct Datagram
        {
            kagune::Buffer data;
            kagune::net::Address from;
            bool truncated; // Packet was bigger than a buffer, the rest is lost
        };

        // Received packet or the reason of the failure
        using RecvResult = std::expected<Datagram, std::error_code>;
        using RecvCallback = std::function<void(RecvResult)>;

        // Count of sent bytes or the reason of the failure
        using SendResult = std::expected<std::size_t, std::error_code>;
        using SendCallback = std::function<void(SendResult)>;

        namespace detail
        {
            // Submits recvmsgs and decodes their CQEs, subclasses decide how the result is delivered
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
                // Decode the layout of a CQE
                Datagram decode_multishot(int res, uint16_t id, uint32_t flags);
                Datagram decode_single(int res, uint16_t id, uint32_t flags);

                kagune::RecvMode mode_;
                msghdr msg_; // Kernel reads it, and fills it on single shot
                sockaddr_in from_;
            };

            // Sends queued packets in order, one SQE at a time
            class SendOperation : public kagune::detail::Operation
            {
            public:
                SendOperation(kagune::Loop &loop, int fd);

                // Add to the queue, owner keeps data alive when it comes from a received buffer
                void send(std::string_view data, kagune::Buffer owner, const kagune::net::Address &to, SendCallback callback, kagune::WriteMode mode);

            protected:
                void prepare(io_uring_sqe *sqe) override;
                void finish(int res, uint32_t flags) override;
                void discard(int res, uint32_t flags) override;

            private:
                struct PendingSend
                {
                    std::string_view data;
                    kagune::Buffer owner;
                    kagune::net::Address to;
                    kagune::WriteMode mode;
                    SendCallback callback;
                };

                // Handle the result of a send
                void advance(int res);

                std::deque<PendingSend> sends_;
                int sent_; // Result of a zero copy send, it waits for the notification
            };
        } // namespace detail

        class UdpSocket : public kagune::net::Socket
        {
        public:
            // Bind an port, throws std::system_error on failure
            static UdpSocket bind(kagune::Loop &loop, uint16_t port);

            // Destructor, stops the operations
            ~UdpSocket() override;

            // Move
            UdpSocket(UdpSocket &&other) noexcept = default;
            UdpSocket &operator=(UdpSocket &&other) noexcept = default;

            // Call the callback for received packets, throws std::system_error if the socket is closed or already receiving
            // Multishot keeps calling it until an error, Single calls it once
            // Multishot can't work with BufferMode::Incremental, it throws ENOTSUP
            void on_recv(RecvCallback callback, kagune::RecvMode mode = kagune::RecvMode::Multishot); // Multi shot as default

            // Send a packet without copying it, throws std::system_error if the socket is closed
            // Data must stay alive until the callback, it is called once for every send, also after close()
            // A failed packet does not affect the next ones
            void send_to(std::string_view data, const kagune::net::Address &to, SendCallback callback = {}, kagune::WriteMode mode = kagune::WriteMode::Normal);

            // Send a received buffer, the socket keeps it alive
            void send_to(kagune::Buffer buffer, const kagune::net::Address &to, SendCallback callback = {}, kagune::WriteMode mode = kagune::WriteMode::Normal);

            // Stop the operations and close the FD, unfinished sends fail with ECANCELED
            void close() override;

            kagune::Protocol proto() override;

        private:
            UdpSocket() = default;

            // Add to the send queue
            void enqueue(std::string_view data, kagune::Buffer owner, const kagune::net::Address &to, SendCallback callback, kagune::WriteMode mode);

            kagune::Loop *loop_ = nullptr;
            std::unique_ptr<detail::RecvOperation> recv_;
            std::unique_ptr<detail::SendOperation> send_;
        };
    } // namespace udp
} // namespace kagune::net
