#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace tsunagi::test
{
    // Connected TCP sockets
    struct SocketPair
    {
        int client;
        int server;
    };

    // Get count of open FDs of this process
    int open_fds();

    // Get the port that a socket is bound to
    uint16_t port_of(int fd);

    // Connect to a local TCP port
    int connect_to(uint16_t port);

    // Connect to a local TCP port over IPv6
    int connect_to_v6(uint16_t port);

    // Create a connection without tsunagi
    SocketPair socket_pair();

    // Write everything with blocking calls
    void write_all(int fd, std::string_view data);

    // Read until size or the end of the connection
    std::string read_all(int fd, std::size_t size);

    // Send a packet to a local UDP port
    void send_packet(uint16_t port, std::string_view data, int fd = -1);

    // Get the same bytes for the same seed
    std::string random_bytes(std::size_t size, unsigned seed = 1);
} // namespace tsunagi::test
