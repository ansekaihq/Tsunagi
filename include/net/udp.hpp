#pragma once

#include "net/socket.hpp"

namespace kagune::net
{
    namespace udp
    {
        class UdpSocket : public kagune::net::Socket
        {
        public:
            // Bind an port, throws std::system_error on failure
            static UdpSocket bind(uint16_t port);

            kagune::Protocol proto() override;
        };
    } // namespace udp
} // namespace kagune::net
