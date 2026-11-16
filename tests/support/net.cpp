#include "support/net.hpp"

#include "support/test.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <random>

/**
 * Constants
 */
constexpr int kMaxCheckedFd = 4096;

namespace
{
    sockaddr_in local_address(uint16_t port)
    {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);

        return addr;
    }
} // namespace

int tsunagi::test::open_fds()
{
    int count = 0;

    for (int fd = 0; fd < kMaxCheckedFd; fd++)
    {
        count += ::fcntl(fd, F_GETFD) != -1;
    }

    return count;
}

uint16_t tsunagi::test::port_of(int fd)
{
    sockaddr_in addr{};
    socklen_t size = sizeof(addr);

    TSUNAGI_CHECK(::getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &size) == 0);

    return ntohs(addr.sin_port);
}

int tsunagi::test::connect_to(uint16_t port)
{
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr = local_address(port);

    TSUNAGI_CHECK(::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);

    return fd;
}

int tsunagi::test::connect_to_v6(uint16_t port)
{
    int fd = ::socket(AF_INET6, SOCK_STREAM, 0);

    sockaddr_in6 addr{};
    addr.sin6_family = AF_INET6;
    addr.sin6_addr = in6addr_loopback;
    addr.sin6_port = htons(port);

    TSUNAGI_CHECK(::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);

    return fd;
}

tsunagi::test::SocketPair tsunagi::test::socket_pair()
{
    int listener = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr = local_address(0);

    TSUNAGI_CHECK(::bind(listener, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
    TSUNAGI_CHECK(::listen(listener, 1) == 0);

    int client = connect_to(port_of(listener));
    int server = ::accept(listener, nullptr, nullptr);

    TSUNAGI_CHECK(server >= 0);
    ::close(listener);

    return {client, server};
}

void tsunagi::test::write_all(int fd, std::string_view data)
{
    while (!data.empty())
    {
        ssize_t written = ::write(fd, data.data(), data.size());

        TSUNAGI_CHECK(written > 0);
        data.remove_prefix(written);
    }
}

std::string tsunagi::test::read_all(int fd, std::size_t size)
{
    std::string data(size, '\0');
    std::size_t received = 0;

    while (received < size)
    {
        ssize_t count = ::read(fd, data.data() + received, size - received);
        if (count <= 0)
        {
            break;
        }

        received += count;
    }

    data.resize(received);

    return data;
}

void tsunagi::test::send_packet(uint16_t port, std::string_view data, int fd)
{
    int socket = fd >= 0 ? fd : ::socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in addr = local_address(port);

    ssize_t sent = ::sendto(socket, data.data(), data.size(), 0, reinterpret_cast<sockaddr *>(&addr), sizeof(addr));
    TSUNAGI_CHECK(sent == static_cast<ssize_t>(data.size()));

    if (fd < 0)
    {
        ::close(socket);
    }
}

std::string tsunagi::test::random_bytes(std::size_t size, unsigned seed)
{
    std::mt19937 generator(seed);
    std::string data(size, '\0');

    for (char &byte : data)
    {
        byte = static_cast<char>(generator());
    }

    return data;
}
