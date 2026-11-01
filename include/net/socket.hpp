#pragma once

#include <cstdint>

namespace kagune
{
    enum class Protocol
    {
        Tcp,
        Udp
    };

    enum class AcceptMode
    {
        Single,   // Accept as single shot
        Multishot // Accept as multi shot
    };

    enum class RecvMode
    {
        Single,   // Recv as single shot
        Multishot // Recv as multi shot
    };

    enum class WriteMode
    {
        Copy,
        Zerocopy // Soon
    };

    namespace net
    {
        class Socket
        {
        public:
            // Constructor
            Socket();

            // Get protocol type of this socket
            virtual kagune::Protocol proto() = 0;

            // Get && Set FD
            uint16_t fd();
            void set_fd(uint16_t fd);

        private:
            uint16_t fd_;
        };
    } // namespace net
} // namespace kagune