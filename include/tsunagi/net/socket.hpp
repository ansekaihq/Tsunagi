#pragma once

#include <cstdint>

namespace tsunagi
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

    enum class PortMode
    {
        Exclusive, // Only one socket can use the port
        Shared     // Sockets of this user share the port, kernel spreads connections between them
    };

    enum class IpMode
    {
        V4,   // Only IPv4
        V6,   // Only IPv6
        Dual  // IPv6 socket that also takes IPv4, addresses of IPv4 peers look like ::ffff:1.2.3.4
    };

    enum class KeepAliveMode
    {
        Off,
        On // Kernel checks idle connections and ends the dead ones
    };

    enum class WriteMode
    {
        Normal,    // Kernel copies the data to the socket
        Zctx,      // NIC reads the data from user memory, it pays off with big writes
        ZctxFixed, // Zctx without pinning pages on every send, needs registered buffers and data from them
        Coalesced  // Queued writes of this mode go out with one sendmsg, only for TCP
    };

    namespace net
    {
        // FD value of a socket that is not open
        inline constexpr int kInvalidFd = -1;

        class Socket
        {
        public:
            // Constructor
            Socket();

            // Destructor, closes the FD
            virtual ~Socket();

            // Socket owns its FD, so it can be moved but not copied
            Socket(const Socket &) = delete;
            Socket &operator=(const Socket &) = delete;
            Socket(Socket &&other) noexcept;
            Socket &operator=(Socket &&other) noexcept;

            // Get protocol type of this socket
            virtual tsunagi::Protocol proto() = 0;

            // Get && Set FD, set_fd closes the old FD and takes ownership of the new one
            int fd() const;
            void set_fd(int fd);

            // Close the FD, safe to call more than once
            virtual void close();

        protected:
            // Give up the ownership of the FD without closing it
            int release_fd();

        private:
            int fd_;
        };
    } // namespace net
} // namespace tsunagi