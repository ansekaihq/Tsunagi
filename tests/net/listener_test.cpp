#include "kagune/kagune.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <functional>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

using kagune::AcceptMode;
using kagune::Loop;
using kagune::LoopOptions;
using kagune::net::kInvalidFd;
using kagune::net::tcp::AcceptResult;
using kagune::net::tcp::Listener;
using kagune::net::tcp::Stream;
using kagune::test::connect_to;
using kagune::test::port_of;

namespace
{
    constexpr LoopOptions kSmallLoop{.entries = 64, .buffer_count = 16, .buffer_size = 2048};

    constexpr auto kIgnore = [](AcceptResult) {};
    constexpr auto kNever = [](AcceptResult) { KAGUNE_CHECK(false); };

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

KAGUNE_TEST(multishot_accepts_all)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0);
    std::vector<int> clients;
    int accepted = 0;

    for (int index = 0; index < 50; index++)
    {
        clients.push_back(connect_to(port_of(listener.fd())));
    }

    listener.on_accept([&](AcceptResult stream)
    {
        KAGUNE_CHECK(stream.has_value());
        KAGUNE_CHECK(stream->loop() == &loop);

        if (++accepted == 50)
        {
            listener.close();
        }
    });

    loop.run();

    KAGUNE_CHECK(accepted == 50);

    // Streams that nobody keeps are closed
    for (int client : clients)
    {
        char byte;
        KAGUNE_CHECK(::read(client, &byte, 1) == 0);
        ::close(client);
    }
}

KAGUNE_TEST(accepted_streams_have_no_delay)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0);
    int client = connect_to(port_of(listener.fd()));

    listener.on_accept([&](AcceptResult stream)
    {
        int value = 0;
        socklen_t size = sizeof(value);

        KAGUNE_CHECK(stream.has_value());
        KAGUNE_CHECK(::getsockopt(stream->fd(), IPPROTO_TCP, TCP_NODELAY, &value, &size) == 0);
        KAGUNE_CHECK(value == 1);

        listener.close();
    });

    loop.run();
    ::close(client);
}

KAGUNE_TEST(single_fires_once)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0, {.accept_mode = kagune::AcceptMode::Single});
    int first = connect_to(port_of(listener.fd()));
    int second = connect_to(port_of(listener.fd()));
    int accepted = 0;

    listener.on_accept([&](AcceptResult) { accepted++; });
    loop.run();

    KAGUNE_CHECK(accepted == 1);

    listener.on_accept([&](AcceptResult) { accepted++; });
    loop.run();

    KAGUNE_CHECK(accepted == 2);

    ::close(first);
    ::close(second);
}

KAGUNE_TEST(single_can_rearm_from_its_callback)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0, {.accept_mode = kagune::AcceptMode::Single});
    std::vector<int> clients;
    int accepted = 0;

    for (int index = 0; index < 5; index++)
    {
        clients.push_back(connect_to(port_of(listener.fd())));
    }

    kagune::net::tcp::AcceptCallback callback = [&](AcceptResult stream)
    {
        KAGUNE_CHECK(stream.has_value());

        if (++accepted < 5)
        {
            listener.on_accept(callback);
        }
    };

    listener.on_accept(callback);
    loop.run();

    KAGUNE_CHECK(accepted == 5);

    for (int client : clients)
    {
        ::close(client);
    }
}

KAGUNE_TEST(close_in_single_callback)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0, {.accept_mode = kagune::AcceptMode::Single});
    int client = connect_to(port_of(listener.fd()));

    listener.on_accept([&](AcceptResult) { listener.close(); });
    loop.run();

    KAGUNE_CHECK(listener.fd() == kInvalidFd);

    ::close(client);
}

KAGUNE_TEST(wrong_on_accept_calls_fail)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0);

    listener.on_accept(kIgnore);
    KAGUNE_CHECK(error_of([&] { listener.on_accept(kIgnore); }) == EALREADY);

    listener.close();
    KAGUNE_CHECK(error_of([&] { listener.on_accept(kIgnore); }) == EBADF);

    loop.run();
}

KAGUNE_TEST(listener_can_move_while_accepting)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0);
    int client = connect_to(port_of(listener.fd()));
    std::optional<Listener> moved;
    int accepted = 0;

    listener.on_accept([&](AcceptResult)
    {
        accepted++;
        moved->close();
    });

    moved.emplace(std::move(listener));
    loop.run();

    KAGUNE_CHECK(accepted == 1);

    ::close(client);
}

KAGUNE_TEST(destroyed_listener_ends_run)
{
    Loop loop(kSmallLoop);

    {
        auto listener = Listener::listen(loop, 0);
        listener.on_accept(kNever);
    }

    loop.run();
}

KAGUNE_TEST(loop_can_die_with_a_retired_accept)
{
    Loop loop(kSmallLoop);

    auto listener = Listener::listen(loop, 0);
    listener.on_accept(kNever);
    listener.close();
}

KAGUNE_TEST(connection_of_a_cancelled_accept_is_closed)
{
    Loop loop(kSmallLoop);
    int client;

    {
        auto listener = Listener::listen(loop, 0);
        uint16_t port = port_of(listener.fd());

        listener.on_accept(kNever);
        client = connect_to(port);
    }

    loop.run();
    ::close(client);
}

KAGUNE_TEST(move_assign_stops_the_old_accept)
{
    Loop loop(kSmallLoop);
    auto first = Listener::listen(loop, 0);
    auto second = Listener::listen(loop, 0);

    first.on_accept(kNever);
    first = std::move(second);
    first.close();

    loop.run();
}

KAGUNE_TEST(out_of_fds_recovers_by_itself)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0);
    int client = connect_to(port_of(listener.fd()));
    std::vector<int> fillers;
    int errors = 0;
    int accepted = 0;

    rlimit old_limit;
    KAGUNE_CHECK(::getrlimit(RLIMIT_NOFILE, &old_limit) == 0);

    // No free FD is left for the accept
    rlimit limit = old_limit;
    limit.rlim_cur = 4096;
    KAGUNE_CHECK(::setrlimit(RLIMIT_NOFILE, &limit) == 0);

    for (int fd = ::dup(0); fd >= 0; fd = ::dup(0))
    {
        fillers.push_back(fd);
    }

    listener.on_accept([&](AcceptResult stream)
    {
        if (stream.has_value())
        {
            accepted++;
            listener.close();
            return;
        }

        KAGUNE_CHECK(stream.error().value() == EMFILE);
        KAGUNE_CHECK(error_of([&] { listener.on_accept(kIgnore); }) == EALREADY);

        // Free the FDs after the second try, it has to keep trying
        if (++errors == 2)
        {
            for (int fd : fillers)
            {
                ::close(fd);
            }

            fillers.clear();
            KAGUNE_CHECK(::setrlimit(RLIMIT_NOFILE, &old_limit) == 0);
        }
    });

    loop.run();

    KAGUNE_CHECK(errors == 2);
    KAGUNE_CHECK(accepted == 1);

    ::close(client);
}

KAGUNE_TEST(closing_in_a_retry_stops_it)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0);
    int client = connect_to(port_of(listener.fd()));
    std::vector<int> fillers;
    int errors = 0;

    rlimit old_limit;
    KAGUNE_CHECK(::getrlimit(RLIMIT_NOFILE, &old_limit) == 0);

    rlimit limit = old_limit;
    limit.rlim_cur = 4096;
    KAGUNE_CHECK(::setrlimit(RLIMIT_NOFILE, &limit) == 0);

    for (int fd = ::dup(0); fd >= 0; fd = ::dup(0))
    {
        fillers.push_back(fd);
    }

    listener.on_accept([&](AcceptResult stream)
    {
        KAGUNE_CHECK(!stream.has_value());
        errors++;
        listener.close();
    });

    loop.run();

    for (int fd : fillers)
    {
        ::close(fd);
    }

    KAGUNE_CHECK(::setrlimit(RLIMIT_NOFILE, &old_limit) == 0);
    KAGUNE_CHECK(errors == 1);

    ::close(client);
}

KAGUNE_TEST(keep_alive_mode_reaches_the_stream)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0, {.keep_alive_mode = kagune::KeepAliveMode::On, .keep_alive_idle = 42, .keep_alive_interval = 7, .keep_alive_count = 3});
    int client = connect_to(port_of(listener.fd()));

    auto option = [](int fd, int level, int name)
    {
        int value = 0;
        socklen_t size = sizeof(value);

        KAGUNE_CHECK(::getsockopt(fd, level, name, &value, &size) == 0);

        return value;
    };

    listener.on_accept([&](AcceptResult stream)
    {
        KAGUNE_CHECK(stream.has_value());
        KAGUNE_CHECK(option(stream->fd(), SOL_SOCKET, SO_KEEPALIVE) == 1);
        KAGUNE_CHECK(option(stream->fd(), IPPROTO_TCP, TCP_KEEPIDLE) == 42);
        KAGUNE_CHECK(option(stream->fd(), IPPROTO_TCP, TCP_KEEPINTVL) == 7);
        KAGUNE_CHECK(option(stream->fd(), IPPROTO_TCP, TCP_KEEPCNT) == 3);

        listener.close();
    });

    loop.run();

    ::close(client);
}

KAGUNE_TEST(keep_alive_is_off_by_default)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0);
    int client = connect_to(port_of(listener.fd()));

    listener.on_accept([&](AcceptResult stream)
    {
        int value = 1;
        socklen_t size = sizeof(value);

        KAGUNE_CHECK(stream.has_value());
        KAGUNE_CHECK(::getsockopt(stream->fd(), SOL_SOCKET, SO_KEEPALIVE, &value, &size) == 0);
        KAGUNE_CHECK(value == 0);

        listener.close();
    });

    loop.run();

    ::close(client);
}

KAGUNE_TEST(backlog_limits_waiting_connections)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0, {.backlog = 1});
    uint16_t port = port_of(listener.fd());
    std::vector<int> clients;

    // The kernel takes backlog + 1 connections, the rest stay in SYN_SENT
    for (int index = 0; index < 2; index++)
    {
        clients.push_back(connect_to(port));
    }

    int late = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);

    KAGUNE_CHECK(::connect(late, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0);
    KAGUNE_CHECK(errno == EINPROGRESS);

    pollfd waiting{late, POLLOUT, 0};
    KAGUNE_CHECK(::poll(&waiting, 1, 100) == 0);

    ::close(late);

    for (int client : clients)
    {
        ::close(client);
    }
}

KAGUNE_TEST(ipv6_listener_accepts_ipv6)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0, {.ip_mode = kagune::IpMode::V6});
    int client = kagune::test::connect_to_v6(port_of(listener.fd()));
    int accepted = 0;

    KAGUNE_CHECK(client >= 0);

    listener.on_accept([&](AcceptResult stream)
    {
        KAGUNE_CHECK(stream.has_value());
        accepted++;
        listener.close();
    });

    loop.run();

    KAGUNE_CHECK(accepted == 1);

    ::close(client);
}

KAGUNE_TEST(ipv6_only_refuses_ipv4)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0, {.ip_mode = kagune::IpMode::V6});
    int client = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port_of(listener.fd()));

    KAGUNE_CHECK(::connect(client, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0);
    KAGUNE_CHECK(errno == ECONNREFUSED);

    ::close(client);
}

KAGUNE_TEST(dual_listener_accepts_both)
{
    Loop loop(kSmallLoop);
    auto listener = Listener::listen(loop, 0, {.ip_mode = kagune::IpMode::Dual});
    int v4 = connect_to(port_of(listener.fd()));
    int v6 = kagune::test::connect_to_v6(port_of(listener.fd()));
    int accepted = 0;

    KAGUNE_CHECK(v6 >= 0);

    listener.on_accept([&](AcceptResult stream)
    {
        KAGUNE_CHECK(stream.has_value());

        if (++accepted == 2)
        {
            listener.close();
        }
    });

    loop.run();

    KAGUNE_CHECK(accepted == 2);

    ::close(v4);
    ::close(v6);
}

KAGUNE_TEST(many_listeners_work_together)
{
    Loop loop(kSmallLoop);
    std::vector<Listener> listeners;
    std::vector<int> clients;
    int accepted = 0;

    listeners.reserve(3);

    for (int index = 0; index < 3; index++)
    {
        listeners.push_back(Listener::listen(loop, 0));
        clients.push_back(connect_to(port_of(listeners[index].fd())));

        listeners[index].on_accept([&, index](AcceptResult stream)
        {
            KAGUNE_CHECK(stream.has_value());
            accepted++;
            listeners[index].close();
        });
    }

    loop.run();

    KAGUNE_CHECK(accepted == 3);

    for (int client : clients)
    {
        ::close(client);
    }
}
