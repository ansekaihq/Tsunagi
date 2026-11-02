#pragma once

namespace kagune
{
    enum class Protocol
    {
        Tcp,
        Udp
    };

    namespace net
    {
        class Socket
        {
        public:
            Socket();

            virtual kagune::Protocol proto() = 0;
        };
    } // namespace net
} // namespace kagune