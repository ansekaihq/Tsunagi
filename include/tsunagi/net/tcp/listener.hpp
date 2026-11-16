#pragma once

#include "tsunagi/core/loop.hpp"
#include "tsunagi/net/address.hpp"
#include "tsunagi/net/options.hpp"
#include "tsunagi/net/socket.hpp"
#include "tsunagi/net/tcp/accept_operation.hpp"

#include <cstdint>
#include <memory>
#include <string_view>

namespace tsunagi::net::tcp
{
    class Listener : public tsunagi::net::Socket
    {
    public:
        // Listen an port, throws std::system_error on failure
        static Listener listen(tsunagi::Loop &loop, uint16_t port, const tsunagi::ListenOptions &options = {});

        // Listen only an address of this machine like 127.0.0.1 or ::1, throws std::system_error on failure
        static Listener listen(tsunagi::Loop &loop, std::string_view ip, uint16_t port, const tsunagi::ListenOptions &options = {});

        // Destructor, stops the accept
        ~Listener() override;

        // Move
        Listener(Listener &&other) noexcept = default;
        Listener &operator=(Listener &&other) noexcept = default;

        // Call the callback for accepted connections, throws std::system_error if the listener is closed or already accepting
        // Multishot keeps calling it and tries again when the process is out of FDs or memory, the callback sees these errors
        // Other errors end it, Single calls it once
        void on_accept(AcceptCallback callback);

        // Stop the accept and close the FD
        void close() override;

        tsunagi::Protocol proto() override;

        // Get accept mode of this listener
        tsunagi::AcceptMode mode() const;

    private:
        Listener() = default;

        // Create the socket
        static Listener open(tsunagi::Loop &loop, const tsunagi::net::Address &address, const tsunagi::ListenOptions &options);

        tsunagi::Loop *loop_ = nullptr;
        tsunagi::AcceptMode mode_ = tsunagi::AcceptMode::Multishot;
        std::unique_ptr<detail::AcceptOperation> operation_;
    };
} // namespace tsunagi::net::tcp
