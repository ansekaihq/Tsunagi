#pragma once

#include "core/buffer.hpp"
#include "core/loop.hpp"
#include "net/address.hpp"
#include "net/socket.hpp"
#include "net/udp/recv_operation.hpp"
#include "net/udp/send_operation.hpp"

#include <cstdint>
#include <memory>
#include <string_view>

namespace kagune::net::udp
{
    class UdpSocket : public kagune::net::Socket
    {
    public:
        // Bind an port, throws std::system_error on failure
        static UdpSocket bind(kagune::Loop &loop, uint16_t port, kagune::PortMode port_mode = kagune::PortMode::Exclusive); // Exclusive as default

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
} // namespace kagune::net::udp
