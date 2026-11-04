#pragma once

#include <netinet/in.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace kagune::net
{
    // IPv4 address and port
    class Address
    {
    public:
        // Empty address
        Address();

        // Parse the ip, throws std::system_error if it is not valid
        Address(std::string_view ip, uint16_t port);

        explicit Address(const sockaddr_in &addr);

        // Get the ip as text
        std::string ip() const;

        // Get the port
        uint16_t port() const;

        // Get the address for system calls
        const sockaddr_in &native() const;

    private:
        sockaddr_in addr_;
    };
} // namespace kagune::net
