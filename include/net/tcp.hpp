#pragma once

#include "net/socket.hpp"

namespace kagune::net
{
    namespace tcp
    {
        class Listener : public kagune::net::Socket
        {
        public:
            // Listen an port
            static Listener listen(uint16_t port, kagune::AcceptMode mode = kagune::AcceptMode::Multishot); // Multi shot as default

            kagune::Protocol proto() override;
        };

        class Stream
        {
        };
    } // namespace tcp
} // namespace kagune::net