#include "tsunagi/tsunagi.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <system_error>
#include <type_traits>
#include <utility>

using tsunagi::Loop;
using tsunagi::LoopOptions;
using tsunagi::net::Address;
using tsunagi::net::kInvalidFd;
using tsunagi::net::tcp::Listener;
using tsunagi::net::tcp::Stream;
using tsunagi::net::udp::UdpSocket;
using tsunagi::test::port_of;

static_assert(!std::is_copy_constructible_v<Listener>);
static_assert(std::is_nothrow_move_constructible_v<Listener>);
static_assert(std::is_nothrow_move_assignable_v<Stream>);
static_assert(std::is_nothrow_move_assignable_v<UdpSocket>);

namespace
{
    constexpr LoopOptions kSmallLoop{.entries = 64, .buffer_count = 16, .buffer_size = 2048};

    bool is_open(int fd)
    {
        return ::fcntl(fd, F_GETFD) != -1;
    }

    // Get the error of a function that must throw
    template <typename Function>
    int error_of(Function function)
    {
        try
        {
            function();
        }
        catch (const std::system_error &error)
        {
            return error.code().value();
        }

        return 0;
    }
} // namespace

TSUNAGI_TEST(address_parses_and_prints)
{
    Address address("192.168.1.7", 9000);

    TSUNAGI_CHECK(address.ip() == "192.168.1.7");
    TSUNAGI_CHECK(address.port() == 9000);
    TSUNAGI_CHECK(error_of([] { Address("not an ip", 1); }) == EINVAL);
}

TSUNAGI_TEST(address_works_with_ipv6)
{
    Address address("2001:db8::1", 9000);

    TSUNAGI_CHECK(address.v6());
    TSUNAGI_CHECK(address.ip() == "2001:db8::1");
    TSUNAGI_CHECK(address.port() == 9000);
    TSUNAGI_CHECK(address.size() == sizeof(sockaddr_in6));
    TSUNAGI_CHECK(!Address("127.0.0.1", 1).v6());
    TSUNAGI_CHECK(Address("127.0.0.1", 1).size() == sizeof(sockaddr_in));
}

TSUNAGI_TEST(move_gives_the_fd)
{
    Loop loop(kSmallLoop);

    auto listener = Listener::listen(loop, 0);
    int fd = listener.fd();

    Listener moved = std::move(listener);

    TSUNAGI_CHECK(moved.fd() == fd);
    TSUNAGI_CHECK(listener.fd() == kInvalidFd);
}

TSUNAGI_TEST(self_move_keeps_the_fd)
{
    Loop loop(kSmallLoop);

    auto listener = Listener::listen(loop, 0);
    int fd = listener.fd();

    Listener &same = listener;
    listener = std::move(same);

    TSUNAGI_CHECK(listener.fd() == fd);
    TSUNAGI_CHECK(is_open(fd));
}

TSUNAGI_TEST(move_assign_closes_the_old_fd)
{
    Loop loop(kSmallLoop);

    auto first = UdpSocket::bind(loop, 0);
    auto second = UdpSocket::bind(loop, 0);
    int old_fd = first.fd();
    int new_fd = second.fd();

    first = std::move(second);

    TSUNAGI_CHECK(first.fd() == new_fd);
    TSUNAGI_CHECK(!is_open(old_fd));
}

TSUNAGI_TEST(close_is_safe_twice)
{
    Loop loop(kSmallLoop);

    auto listener = Listener::listen(loop, 0);
    int fd = listener.fd();

    listener.close();
    listener.close();

    TSUNAGI_CHECK(listener.fd() == kInvalidFd);
    TSUNAGI_CHECK(!is_open(fd));
}

TSUNAGI_TEST(set_fd_replaces_the_old_fd)
{
    Loop loop(kSmallLoop);
    auto pair = tsunagi::test::socket_pair();

    Stream stream(loop, pair.server);
    int other = ::dup(pair.client);

    stream.set_fd(other);

    TSUNAGI_CHECK(!is_open(pair.server));
    TSUNAGI_CHECK(stream.fd() == other);

    stream.set_fd(other);

    TSUNAGI_CHECK(is_open(other));

    ::close(pair.client);
}

TSUNAGI_TEST(protocols_are_right)
{
    Loop loop(kSmallLoop);
    auto pair = tsunagi::test::socket_pair();

    auto listener = Listener::listen(loop, 0);
    auto socket = UdpSocket::bind(loop, 0);
    Stream stream(loop, pair.server);

    TSUNAGI_CHECK(listener.proto() == tsunagi::Protocol::Tcp);
    TSUNAGI_CHECK(stream.proto() == tsunagi::Protocol::Tcp);
    TSUNAGI_CHECK(socket.proto() == tsunagi::Protocol::Udp);

    ::close(pair.client);
}

TSUNAGI_TEST(busy_ports_fail)
{
    Loop loop(kSmallLoop);

    auto listener = Listener::listen(loop, 0);
    auto socket = UdpSocket::bind(loop, 0);

    TSUNAGI_CHECK(error_of([&] { Listener::listen(loop, port_of(listener.fd())); }) == EADDRINUSE);
    TSUNAGI_CHECK(error_of([&] { UdpSocket::bind(loop, port_of(socket.fd())); }) == EADDRINUSE);
}

TSUNAGI_TEST(shared_port_can_be_used_twice)
{
    Loop loop(kSmallLoop);

    auto first = Listener::listen(loop, 0, {.port_mode = tsunagi::PortMode::Shared});
    uint16_t port = port_of(first.fd());
    auto second = Listener::listen(loop, port, {.port_mode = tsunagi::PortMode::Shared});

    TSUNAGI_CHECK(second.fd() >= 0);
    TSUNAGI_CHECK(error_of([&] { Listener::listen(loop, port); }) == EADDRINUSE);
}

TSUNAGI_TEST(shared_udp_port_can_be_used_twice)
{
    Loop loop(kSmallLoop);

    auto first = UdpSocket::bind(loop, 0, {.port_mode = tsunagi::PortMode::Shared});
    uint16_t port = port_of(first.fd());
    auto second = UdpSocket::bind(loop, port, {.port_mode = tsunagi::PortMode::Shared});

    TSUNAGI_CHECK(second.fd() >= 0);
    TSUNAGI_CHECK(error_of([&] { UdpSocket::bind(loop, port); }) == EADDRINUSE);
}

TSUNAGI_TEST(shared_udp_port_gets_packets_on_every_socket)
{
    Loop loop({.entries = 64, .buffer_count = 64, .buffer_size = 2048});

    auto first = UdpSocket::bind(loop, 0, {.port_mode = tsunagi::PortMode::Shared});
    uint16_t port = port_of(first.fd());
    auto second = UdpSocket::bind(loop, port, {.port_mode = tsunagi::PortMode::Shared});
    int first_count = 0;
    int second_count = 0;

    auto stop_at_total = [&]
    {
        if (first_count + second_count == 200)
        {
            first.close();
            second.close();
        }
    };

    first.on_recv([&](tsunagi::net::udp::RecvResult packet)
    {
        TSUNAGI_CHECK(packet.has_value());
        first_count++;
        stop_at_total();
    });

    second.on_recv([&](tsunagi::net::udp::RecvResult packet)
    {
        TSUNAGI_CHECK(packet.has_value());
        second_count++;
        stop_at_total();
    });

    // Kernel picks the socket with the address of the sender, so every packet comes from a new socket
    for (int index = 0; index < 200; index++)
    {
        tsunagi::test::send_packet(port, "x");
    }

    loop.run();

    TSUNAGI_CHECK(first_count > 0);
    TSUNAGI_CHECK(second_count > 0);
}

TSUNAGI_TEST(listen_on_a_chosen_address)
{
    Loop loop(kSmallLoop);

    auto listener = Listener::listen(loop, "127.0.0.2", 0);
    int port = port_of(listener.fd());

    sockaddr_in addr{};
    socklen_t size = sizeof(addr);

    TSUNAGI_CHECK(::getsockname(listener.fd(), reinterpret_cast<sockaddr *>(&addr), &size) == 0);
    TSUNAGI_CHECK(Address(reinterpret_cast<sockaddr *>(&addr), size).ip() == "127.0.0.2");

    // Only that address listens, another loopback address has nothing on this port
    int client = ::socket(AF_INET, SOCK_STREAM, 0);

    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);

    TSUNAGI_CHECK(::connect(client, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0);
    TSUNAGI_CHECK(errno == ECONNREFUSED);

    ::close(client);
}

TSUNAGI_TEST(listen_on_ipv6_loopback_accepts)
{
    Loop loop(kSmallLoop);

    auto listener = Listener::listen(loop, "::1", 0);
    int client = tsunagi::test::connect_to_v6(port_of(listener.fd()));
    int accepted = 0;

    listener.on_accept([&](tsunagi::net::tcp::AcceptResult stream)
    {
        TSUNAGI_CHECK(stream.has_value());
        accepted++;
        listener.close();
    });

    loop.run();

    TSUNAGI_CHECK(accepted == 1);

    ::close(client);
}

TSUNAGI_TEST(wrong_addresses_fail)
{
    Loop loop(kSmallLoop);

    TSUNAGI_CHECK(error_of([&] { Listener::listen(loop, "not an ip", 0); }) == EINVAL);
    TSUNAGI_CHECK(error_of([&] { Listener::listen(loop, "192.0.2.1", 0); }) == EADDRNOTAVAIL);
    TSUNAGI_CHECK(error_of([&] { UdpSocket::bind(loop, "192.0.2.1", 0); }) == EADDRNOTAVAIL);
}

TSUNAGI_TEST(udp_binds_a_chosen_address)
{
    Loop loop(kSmallLoop);

    auto socket = UdpSocket::bind(loop, "127.0.0.2", 0);
    bool received = false;

    socket.on_recv([&](tsunagi::net::udp::RecvResult packet)
    {
        TSUNAGI_CHECK(packet.has_value());
        received = true;
        socket.close();
    });

    auto sender = UdpSocket::bind(loop, 0);
    sender.send_to("x", Address("127.0.0.2", port_of(socket.fd())));

    loop.run();

    TSUNAGI_CHECK(received);
}
