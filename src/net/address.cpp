#include "tsunagi/net/address.hpp"

#include <arpa/inet.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <system_error>

/**
 * Usings
 */
using Address = tsunagi::net::Address;

Address::Address() : v6_{}
{
    any_.sa_family = AF_INET;
}

Address::Address(std::string_view ip, uint16_t port) : Address()
{
    std::string text(ip);

    if (::inet_pton(AF_INET, text.c_str(), &v4_.sin_addr) == 1)
    {
        v4_.sin_port = htons(port);
        return;
    }

    if (::inet_pton(AF_INET6, text.c_str(), &v6_.sin6_addr) != 1)
    {
        throw std::system_error(EINVAL, std::system_category(), "inet_pton");
    }

    v6_.sin6_family = AF_INET6;
    v6_.sin6_port = htons(port);
}

Address::Address(const sockaddr *addr, socklen_t size) : Address()
{
    std::memcpy(&v6_, addr, std::min<std::size_t>(size, sizeof(v6_)));
}

/**
 * Get any address of a family
 */
Address Address::any(tsunagi::IpMode mode, uint16_t port)
{
    return mode == tsunagi::IpMode::V4 ? Address("0.0.0.0", port) : Address("::", port);
}

/**
 * Get the ip as text
 */
std::string Address::ip() const
{
    char text[INET6_ADDRSTRLEN];

    if (v6())
    {
        ::inet_ntop(AF_INET6, &v6_.sin6_addr, text, sizeof(text));
    }
    else
    {
        ::inet_ntop(AF_INET, &v4_.sin_addr, text, sizeof(text));
    }

    return text;
}

/**
 * Get the port
 */
uint16_t Address::port() const
{
    return ntohs(v6() ? v6_.sin6_port : v4_.sin_port);
}

/**
 * Is it an IPv6 address
 */
bool Address::v6() const
{
    return any_.sa_family == AF_INET6;
}

/**
 * Get the address for system calls
 */
const sockaddr *Address::native() const
{
    return &any_;
}

socklen_t Address::size() const
{
    return v6() ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
}
