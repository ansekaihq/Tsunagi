#pragma once

#include "net/socket.hpp"

namespace kagune::net
{
    namespace tcp
    {
        class Listener : public kagune::net::Socket
        {
        public:
            // Listen an port, throws std::system_error on failure
            static Listener listen(uint16_t port, kagune::AcceptMode mode = kagune::AcceptMode::Multishot); // Multi shot as default

            kagune::Protocol proto() override;

            // Get accept mode of this listener
            kagune::AcceptMode mode() const;

        private:
            kagune::AcceptMode mode_ = kagune::AcceptMode::Multishot;
        };

        class Stream : public kagune::net::Socket
        {
        public:
            kagune::Protocol proto() override;
        };
    } // namespace tcp
} // namespace kagune::net