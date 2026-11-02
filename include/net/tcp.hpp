#pragma once

#include "net/socket.hpp"

namespace kagune::net
{
    namespace tcp
    {
        class Listener : public kagune::net::Socket
        {
        public:
            kagune::Protocol proto() override;
        };

        class Stream
        {
        };
    } // namespace tcp
} // namespace kagune::net