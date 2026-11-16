#pragma once

#include "tsunagi/net/socket.hpp"

#include <netinet/in.h>
#include <sys/socket.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace tsunagi::net
{
    // IPv4 or IPv6 address and port
    class Address
    {
    public:
        // Empty address
        Address();

        // Parse the ip, throws std::system_error if it is not valid
        Address(std::string_view ip, uint16_t port);

        // Copy an address that the kernel filled
        Address(const sockaddr *addr, socklen_t size);

        // Get any address of a family for bind
        static Address any(tsunagi::IpMode mode, uint16_t port);

        // Get the ip as text
        std::string ip() const;

        // Get the port
        uint16_t port() const;

        // Is it an IPv6 address
        bool v6() const;

        // Get the address for system calls
        const sockaddr *native() const;
        socklen_t size() const;

    private:
        union
        {
            sockaddr any_;
            sockaddr_in v4_;
            sockaddr_in6 v6_;
        };
    };
} // namespace tsunagi::net
