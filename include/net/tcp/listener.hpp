#pragma once

#include "core/loop.hpp"
#include "net/socket.hpp"
#include "net/tcp/accept_operation.hpp"

#include <cstdint>
#include <memory>

namespace kagune::net::tcp
{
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
} // namespace kagune::net::tcp
