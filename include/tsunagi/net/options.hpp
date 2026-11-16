#pragma once

#include "tsunagi/net/socket.hpp"

namespace tsunagi
{
    // Default size of the queue of connections that wait for an accept, the kernel limits it with net.core.somaxconn
    inline constexpr int kDefaultBacklog = 4096;

    // Default keep alive times, idle and interval are in seconds
    inline constexpr int kDefaultKeepAliveIdle = 60;
    inline constexpr int kDefaultKeepAliveInterval = 10;
    inline constexpr int kDefaultKeepAliveCount = 5;

    struct ListenOptions
    {
        AcceptMode accept_mode = AcceptMode::Multishot;
        PortMode port_mode = PortMode::Exclusive;
        IpMode ip_mode = IpMode::V4;
        KeepAliveMode keep_alive_mode = KeepAliveMode::Off;
        int backlog = kDefaultBacklog;
        int keep_alive_idle = kDefaultKeepAliveIdle;
        int keep_alive_interval = kDefaultKeepAliveInterval;
        int keep_alive_count = kDefaultKeepAliveCount;
    };

    struct BindOptions
    {
        PortMode port_mode = PortMode::Exclusive;
        IpMode ip_mode = IpMode::V4;
    };
} // namespace tsunagi
