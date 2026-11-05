#pragma once

#include "kagune/core/loop.hpp"
#include "kagune/net/address.hpp"
#include "kagune/net/options.hpp"
#include "kagune/net/socket.hpp"
#include "kagune/net/tcp/accept_operation.hpp"

#include <cstdint>
#include <memory>
#include <string_view>

namespace kagune::net::tcp
{
    class Listener : public kagune::net::Socket
    {
    public:
        // Listen an port, throws std::system_error on failure
        static Listener listen(kagune::Loop &loop, uint16_t port, const kagune::ListenOptions &options = {});

        // Listen only an address of this machine like 127.0.0.1 or ::1, throws std::system_error on failure
        static Listener listen(kagune::Loop &loop, std::string_view ip, uint16_t port, const kagune::ListenOptions &options = {});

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

        kagune::Protocol proto() override;

        // Get accept mode of this listener
        kagune::AcceptMode mode() const;

    private:
        Listener() = default;

        // Create the socket
        static Listener open(kagune::Loop &loop, const kagune::net::Address &address, const kagune::ListenOptions &options);

        kagune::Loop *loop_ = nullptr;
        kagune::AcceptMode mode_ = kagune::AcceptMode::Multishot;
        std::unique_ptr<detail::AcceptOperation> operation_;
    };
} // namespace kagune::net::tcp
