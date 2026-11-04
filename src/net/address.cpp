#include "net/address.hpp"

#include <arpa/inet.h>

#include <cerrno>
#include <system_error>

/**
 * Usings
 */
using Address = kagune::net::Address;

Address::Address() : addr_{}
{
    addr_.sin_family = AF_INET;
}

Address::Address(std::string_view ip, uint16_t port) : Address()
{
    std::string text(ip);

    if (::inet_pton(AF_INET, text.c_str(), &addr_.sin_addr) != 1)
    {
        throw std::system_error(EINVAL, std::system_category(), "inet_pton");
    }

    addr_.sin_port = htons(port);
}

Address::Address(const sockaddr_in &addr) : addr_(addr)
{
}

/**
 * Get the ip as text
 */
std::string Address::ip() const
{
    char text[INET_ADDRSTRLEN];
    ::inet_ntop(AF_INET, &addr_.sin_addr, text, sizeof(text));

    return text;
}

/**
 * Get the port
 */
uint16_t Address::port() const
{
    return ntohs(addr_.sin_port);
}

/**
 * Get the address for system calls
 */
const sockaddr_in &Address::native() const
{
    return addr_;
}
