#pragma once

#include "kagune/core/buffer.hpp"
#include "kagune/core/loop.hpp"
#include "kagune/core/write_budget.hpp"
#include "kagune/net/address.hpp"
#include "kagune/net/options.hpp"
#include "kagune/net/socket.hpp"
#include "kagune/net/udp/recv_operation.hpp"
#include "kagune/net/udp/send_operation.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

namespace kagune::net::udp
{
    class UdpSocket : public kagune::net::Socket
    {
    public:
        // Bind an port, throws std::system_error on failure
        static UdpSocket bind(kagune::Loop &loop, uint16_t port, const kagune::BindOptions &options = {});

        // Bind only an address of this machine like 127.0.0.1 or ::1, throws std::system_error on failure
        static UdpSocket bind(kagune::Loop &loop, std::string_view ip, uint16_t port, const kagune::BindOptions &options = {});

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

        // Send a buffer from Loop::allocate(), the socket keeps it alive
        void send_to(kagune::WriteBuffer buffer, const kagune::net::Address &to, SendCallback callback = {}, kagune::WriteMode mode = kagune::WriteMode::Normal);

        // Stop the operations and close the FD, unfinished sends fail with ECANCELED
        void close() override;

        // Get count of bytes that wait in the queue of sends
        std::size_t pending_bytes() const;

        // Is the queue below the limits, sending more is possible but the user should wait for on_drain
        bool writable() const;

        // Set the limits of the queue for writable() and on_drain()
        void set_write_limits(std::size_t high, std::size_t low);

        // Call the function when a full queue drops to the low limit
        void on_drain(kagune::DrainCallback callback);

        kagune::Protocol proto() override;

    private:
        UdpSocket() = default;

        // Create the socket
        static UdpSocket open(kagune::Loop &loop, const kagune::net::Address &address, const kagune::BindOptions &options);

        // Get the operation of sends, throws std::system_error if the socket is closed
        detail::SendOperation &send_operation(const char *name);

        kagune::Loop *loop_ = nullptr;
        std::unique_ptr<detail::RecvOperation> recv_;
        std::unique_ptr<detail::SendOperation> send_;
    };
} // namespace kagune::net::udp
