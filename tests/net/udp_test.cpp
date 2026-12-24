#include "tsunagi/tsunagi.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

using tsunagi::Loop;
using tsunagi::LoopOptions;
using tsunagi::RecvMode;
using tsunagi::WriteMode;
using tsunagi::net::Address;
using tsunagi::net::udp::Datagram;
using tsunagi::net::udp::RecvCallback;
using tsunagi::net::udp::RecvResult;
using tsunagi::net::udp::SendResult;
using tsunagi::net::udp::UdpSocket;
using tsunagi::test::port_of;
using tsunagi::test::send_packet;

namespace
{
    constexpr LoopOptions kSmallLoop{.entries = 64, .buffer_count = 16, .buffer_size = 2048};
    constexpr LoopOptions kShortBuffers{.entries = 64, .buffer_count = 16, .buffer_size = 256};
    constexpr LoopOptions kTinyRing{.entries = 64, .buffer_count = 4, .buffer_size = 512};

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

    Address local(int fd)
    {
        return Address("127.0.0.1", port_of(fd));
    }
} // namespace

TSUNAGI_TEST(multishot_gets_packets_and_senders)
{
    Loop loop(kSmallLoop);
    auto socket = UdpSocket::bind(loop, 0);
    int client = ::socket(AF_INET, SOCK_DGRAM, 0);
    int received = 0;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    TSUNAGI_CHECK(::bind(client, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);

    for (int index = 0; index < 10; index++)
    {
        send_packet(port_of(socket.fd()), "packet" + std::to_string(index), client);
    }

    socket.on_recv([&](RecvResult packet)
    {
        TSUNAGI_CHECK(packet.has_value());
        TSUNAGI_CHECK(packet->data.data() == "packet" + std::to_string(received));
        TSUNAGI_CHECK(packet->from.ip() == "127.0.0.1");
        TSUNAGI_CHECK(packet->from.port() == port_of(client));
        TSUNAGI_CHECK(!packet->truncated);

        if (++received == 10)
        {
            socket.close();
        }
    });

    loop.run();

    TSUNAGI_CHECK(received == 10);
    TSUNAGI_CHECK(loop.buffers().available() == kSmallLoop.buffer_count);

    ::close(client);
}

TSUNAGI_TEST(empty_packet_is_not_an_error)
{
    Loop loop(kSmallLoop);
    auto socket = UdpSocket::bind(loop, 0);

    send_packet(port_of(socket.fd()), "");

    socket.on_recv([&](RecvResult packet)
    {
        TSUNAGI_CHECK(packet.has_value() && packet->data.empty());
        socket.close();
    });

    loop.run();
}

TSUNAGI_TEST(binary_payload_is_kept)
{
    Loop loop(kSmallLoop);
    auto socket = UdpSocket::bind(loop, 0);
    std::string data("a\0b\0c", 5);

    send_packet(port_of(socket.fd()), data);

    socket.on_recv([&](RecvResult packet)
    {
        TSUNAGI_CHECK(packet.has_value() && packet->data.data() == data);
        socket.close();
    });

    loop.run();
}

TSUNAGI_TEST(big_packets_are_truncated)
{
    for (RecvMode mode : {RecvMode::Multishot, RecvMode::Single})
    {
        Loop loop(kShortBuffers);
        auto socket = UdpSocket::bind(loop, 0);
        bool received = false;

        send_packet(port_of(socket.fd()), std::string(1000, 'x'));

        socket.on_recv([&](RecvResult packet)
        {
            TSUNAGI_CHECK(packet.has_value() && packet->truncated);
            TSUNAGI_CHECK(packet->data.size() <= kShortBuffers.buffer_size);

            received = true;
            socket.close();
        }, mode);

        loop.run();

        TSUNAGI_CHECK(received);
    }
}

TSUNAGI_TEST(single_recv_gets_the_sender)
{
    Loop loop(kSmallLoop);
    auto socket = UdpSocket::bind(loop, 0);
    std::vector<std::string> received;

    send_packet(port_of(socket.fd()), "one");
    send_packet(port_of(socket.fd()), "two");

    RecvCallback callback = [&](RecvResult packet)
    {
        TSUNAGI_CHECK(packet.has_value());
        TSUNAGI_CHECK(packet->from.ip() == "127.0.0.1");
        TSUNAGI_CHECK(packet->from.port() != 0);

        received.emplace_back(packet->data.data());

        if (received.size() == 1)
        {
            socket.on_recv(callback, RecvMode::Single);
        }
    };

    socket.on_recv(callback, RecvMode::Single);
    loop.run();

    TSUNAGI_CHECK((received == std::vector<std::string>{"one", "two"}));
    TSUNAGI_CHECK(loop.buffers().available() == kSmallLoop.buffer_count);
}

TSUNAGI_TEST(sends_arrive_in_order)
{
    for (WriteMode mode : {WriteMode::Normal, WriteMode::Zctx})
    {
        Loop loop(kSmallLoop);
        auto sender = UdpSocket::bind(loop, 0);
        auto receiver = UdpSocket::bind(loop, 0);
        Address to = local(receiver.fd());
        std::deque<std::string> packets;
        std::vector<std::string> received;
        int sent = 0;

        receiver.on_recv([&](RecvResult packet)
        {
            TSUNAGI_CHECK(packet.has_value());
            received.emplace_back(packet->data.data());

            if (received.size() == 50)
            {
                receiver.close();
            }
        });

        for (int index = 0; index < 50; index++)
        {
            packets.push_back(std::to_string(index));

            sender.send_to(packets.back(), to, [&](SendResult result)
            {
                TSUNAGI_CHECK(result.has_value());
                sent++;
            }, mode);
        }

        loop.run();

        TSUNAGI_CHECK(sent == 50);

        for (int index = 0; index < 50; index++)
        {
            TSUNAGI_CHECK(received[index] == packets[index]);
        }
    }
}

TSUNAGI_TEST(received_buffer_can_be_sent_back)
{
    for (WriteMode mode : {WriteMode::Normal, WriteMode::Zctx})
    {
        Loop loop(kSmallLoop);
        auto server = UdpSocket::bind(loop, 0);
        auto client = UdpSocket::bind(loop, 0);
        std::string ping = "ping";
        std::string reply;

        server.on_recv([&](RecvResult packet)
        {
            TSUNAGI_CHECK(packet.has_value());
            server.send_to(std::move(packet->data), packet->from, {}, mode);
        });

        client.on_recv([&](RecvResult packet)
        {
            TSUNAGI_CHECK(packet.has_value());

            reply = packet->data.data();

            client.close();
            server.close();
        });

        client.send_to(ping, local(server.fd()));
        loop.run();

        TSUNAGI_CHECK(reply == ping);
        TSUNAGI_CHECK(loop.buffers().available() == kSmallLoop.buffer_count);
    }
}

TSUNAGI_TEST(failed_send_does_not_stop_the_next)
{
    Loop loop(kSmallLoop);
    auto socket = UdpSocket::bind(loop, 0);
    Address to = local(socket.fd());
    std::string big(70000, 'x');
    std::string small = "fine";
    std::error_code error;
    int sent = 0;

    socket.send_to(big, to, [&](SendResult result)
    {
        TSUNAGI_CHECK(!result.has_value());
        error = result.error();
    });

    socket.send_to(small, to, [&](SendResult result)
    {
        TSUNAGI_CHECK(result.has_value());
        sent++;
    });

    loop.run();

    TSUNAGI_CHECK(error.value() == EMSGSIZE);
    TSUNAGI_CHECK(sent == 1);
}

TSUNAGI_TEST(wrong_calls_fail)
{
    Loop loop(kSmallLoop);
    auto socket = UdpSocket::bind(loop, 0);
    auto ignore = [](RecvResult) {};

    socket.on_recv(ignore);
    TSUNAGI_CHECK(error_of([&] { socket.on_recv(ignore); }) == EALREADY);

    socket.close();
    TSUNAGI_CHECK(error_of([&] { socket.on_recv(ignore); }) == EBADF);
    TSUNAGI_CHECK(error_of([&] { socket.send_to("x", Address("127.0.0.1", 1)); }) == EBADF);

    loop.run();
}

TSUNAGI_TEST(hoarded_buffers_park_the_recv)
{
    Loop loop(kTinyRing);
    auto socket = UdpSocket::bind(loop, 0);
    std::vector<Datagram> held;
    std::vector<std::string> received;
    int count = 0;

    for (int index = 0; index < 12; index++)
    {
        send_packet(port_of(socket.fd()), "packet" + std::to_string(index));
    }

    socket.on_recv([&](RecvResult packet)
    {
        TSUNAGI_CHECK(packet.has_value());
        held.push_back(std::move(*packet));

        if (++count == 12)
        {
            socket.close();
        }
    });

    loop.run();

    TSUNAGI_CHECK(held.size() == kTinyRing.buffer_count);

    while (!held.empty())
    {
        for (const Datagram &packet : held)
        {
            received.emplace_back(packet.data.data());
        }

        held.clear();
        loop.run();
    }

    TSUNAGI_CHECK(received.size() == 12);

    for (int index = 0; index < 12; index++)
    {
        TSUNAGI_CHECK(received[index] == "packet" + std::to_string(index));
    }
}

TSUNAGI_TEST(parked_socket_can_be_closed)
{
    Loop loop({.entries = 64, .buffer_count = 2, .buffer_size = 512});
    std::vector<Datagram> held;

    {
        auto socket = UdpSocket::bind(loop, 0);

        for (int index = 0; index < 4; index++)
        {
            send_packet(port_of(socket.fd()), "x");
        }

        socket.on_recv([&](RecvResult packet)
        {
            TSUNAGI_CHECK(packet.has_value());
            held.push_back(std::move(*packet));
        });

        loop.run();

        TSUNAGI_CHECK(held.size() == 2);
    }

    held.clear();
    loop.run();

    TSUNAGI_CHECK(loop.buffers().available() == 2);
}

TSUNAGI_TEST(close_finishes_send_callbacks)
{
    Loop loop(kSmallLoop);
    std::string data = "x";
    int called = 0;

    {
        auto socket = UdpSocket::bind(loop, 0);
        Address to("127.0.0.1", 9);

        socket.send_to(data, to, [&](SendResult) { called++; });

        socket.send_to(data, to, [&](SendResult result)
        {
            TSUNAGI_CHECK(!result.has_value());
            TSUNAGI_CHECK(result.error().value() == ECANCELED);
            called++;
        });
    }

    loop.run();

    TSUNAGI_CHECK(called == 2);
}

TSUNAGI_TEST(destroyed_socket_ends_run)
{
    Loop loop(kSmallLoop);

    {
        auto socket = UdpSocket::bind(loop, 0);

        socket.on_recv([](RecvResult) { TSUNAGI_CHECK(false); });
        socket.send_to("x", Address("127.0.0.1", 9));
    }

    loop.run();

    TSUNAGI_CHECK(loop.buffers().available() == kSmallLoop.buffer_count);
}

TSUNAGI_TEST(socket_can_die_in_its_callback)
{
    Loop loop(kSmallLoop);
    auto socket = std::make_unique<UdpSocket>(UdpSocket::bind(loop, 0));

    send_packet(port_of(socket->fd()), "x");
    socket->on_recv([&](RecvResult) { socket.reset(); });

    loop.run();

    TSUNAGI_CHECK(socket == nullptr);
}

TSUNAGI_TEST(socket_can_move_while_receiving)
{
    Loop loop(kSmallLoop);
    auto socket = UdpSocket::bind(loop, 0);
    uint16_t port = port_of(socket.fd());
    std::optional<UdpSocket> moved;
    int count = 0;

    socket.on_recv([&](RecvResult packet)
    {
        TSUNAGI_CHECK(packet.has_value());
        count++;
        moved->close();
    });

    moved.emplace(std::move(socket));
    send_packet(port, "x");

    loop.run();

    TSUNAGI_CHECK(count == 1);
}

TSUNAGI_TEST(incremental_buffers_need_single_recv)
{
    Loop loop({.entries = 64, .buffer_count = 16, .buffer_size = 2048, .buffer_mode = tsunagi::BufferMode::Incremental});
    auto socket = UdpSocket::bind(loop, 0);

    TSUNAGI_CHECK(error_of([&] { socket.on_recv([](RecvResult) {}); }) == ENOTSUP);
}

TSUNAGI_TEST(ipv6_packets_go_both_ways)
{
    for (RecvMode mode : {RecvMode::Multishot, RecvMode::Single})
    {
        Loop loop(kSmallLoop);
        auto server = UdpSocket::bind(loop, 0, {.ip_mode = tsunagi::IpMode::V6});
        auto client = UdpSocket::bind(loop, 0, {.ip_mode = tsunagi::IpMode::V6});
        std::string ping = "ping";
        std::string reply;

        server.on_recv([&](RecvResult packet)
        {
            TSUNAGI_CHECK(packet.has_value());
            TSUNAGI_CHECK(packet->from.v6());
            TSUNAGI_CHECK(packet->from.ip() == "::1");

            server.send_to(std::move(packet->data), packet->from);
        }, mode);

        client.on_recv([&](RecvResult packet)
        {
            TSUNAGI_CHECK(packet.has_value());

            reply = packet->data.data();

            client.close();
            server.close();
        });

        client.send_to(ping, Address("::1", port_of(server.fd())));
        loop.run();

        TSUNAGI_CHECK(reply == ping);
    }
}

TSUNAGI_TEST(dual_socket_answers_ipv4)
{
    Loop loop(kSmallLoop);
    auto server = UdpSocket::bind(loop, 0, {.ip_mode = tsunagi::IpMode::Dual});
    auto client = UdpSocket::bind(loop, 0);
    std::string ping = "ping";
    std::string reply;

    server.on_recv([&](RecvResult packet)
    {
        TSUNAGI_CHECK(packet.has_value());
        TSUNAGI_CHECK(packet->from.ip() == "::ffff:127.0.0.1");

        server.send_to(std::move(packet->data), packet->from);
    });

    client.on_recv([&](RecvResult packet)
    {
        TSUNAGI_CHECK(packet.has_value());

        reply = packet->data.data();

        client.close();
        server.close();
    });

    client.send_to(ping, Address("127.0.0.1", port_of(server.fd())));
    loop.run();

    TSUNAGI_CHECK(reply == ping);
}

TSUNAGI_TEST(pending_bytes_follow_the_sends)
{
    Loop loop(kSmallLoop);
    auto socket = UdpSocket::bind(loop, 0);
    Address to = local(socket.fd());
    std::string packet(1000, 'x');
    int drains = 0;

    socket.set_write_limits(2500, 500);
    socket.on_drain([&] { drains++; });

    socket.send_to(packet, to);
    socket.send_to(packet, to);

    TSUNAGI_CHECK(socket.pending_bytes() == 2000);
    TSUNAGI_CHECK(socket.writable());

    socket.send_to(packet, to);

    TSUNAGI_CHECK(!socket.writable());

    loop.run();

    TSUNAGI_CHECK(socket.pending_bytes() == 0);
    TSUNAGI_CHECK(drains == 1);
}

// The machine a packet went to answers that nobody listens there: the next recv gets that as its error, and the socket hears whoever comes after
TSUNAGI_TEST(an_error_doesnt_end_a_multishot_recv)
{
    Loop loop(kSmallLoop);
    auto socket = UdpSocket::bind(loop, "127.0.0.1", 0);
    Address to = local(socket.fd());
    uint16_t nobody = 0;

    {
        nobody = port_of(UdpSocket::bind(loop, "127.0.0.1", 0).fd());
    }

    Address closed("127.0.0.1", nobody);

    TSUNAGI_CHECK(::connect(socket.fd(), closed.native(), closed.size()) == 0);

    int errors = 0;
    std::string heard;
    tsunagi::Timer later(loop);
    std::optional<UdpSocket> late;

    socket.on_recv([&](RecvResult packet)
    {
        if (!packet)
        {
            errors++;
            TSUNAGI_CHECK(packet.error() == std::errc::connection_refused);

            // Now somebody does listen there
            late.emplace(UdpSocket::bind(loop, "127.0.0.1", nobody));
            late->send_to("still there", to);
            return;
        }

        heard = packet->data.data();
        socket.close();
        late->close();
        later.stop();
    });

    socket.send_to("hello", closed);
    later.after(std::chrono::seconds(5), [&loop] { loop.stop(); });
    loop.run();

    TSUNAGI_CHECK(errors == 1 && heard == "still there");
}
