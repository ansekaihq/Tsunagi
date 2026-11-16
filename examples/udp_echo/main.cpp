#include "tsunagi/tsunagi.hpp"

#include <algorithm>
#include <iostream>
#include <system_error>
#include <thread>
#include <vector>

using tsunagi::net::udp::RecvResult;
using tsunagi::net::udp::UdpSocket;

/**
 * Constants
 */
constexpr uint16_t kPort = 9000;
constexpr unsigned kMaxWorkers = 16;
constexpr unsigned kEntries = 1024;
constexpr unsigned kBufferCount = 1024;
constexpr unsigned kBufferSize = 2048; // Enough for a normal packet, a bigger one comes with truncated set

// Every worker has its own loop and socket, the kernel picks a worker with the address of the sender
void worker(unsigned id)
{
    tsunagi::Loop loop({.entries = kEntries,
                       .buffer_count = kBufferCount,
                       .buffer_size = kBufferSize,
                       .write_small_count = 0,
                       .write_medium_count = 0,
                       .write_large_count = 0,
                       .cpu = static_cast<int>(id)});

    auto socket = UdpSocket::bind(loop, kPort, {.port_mode = tsunagi::PortMode::Shared});

    socket.on_recv([&socket](RecvResult packet)
    {
        if (!packet)
        {
            std::cerr << "recv failed: " << packet.error().message() << std::endl;
            return;
        }

        // Socket keeps the buffer alive until the packet is sent, so nothing is copied
        socket.send_to(std::move(packet->data), packet->from);
    });

    loop.run();
}

// Sends every packet back to its sender
int main()
{
    unsigned count = std::clamp(std::thread::hardware_concurrency() / 2, 1u, kMaxWorkers);

    std::vector<std::jthread> workers;
    for (unsigned id = 0; id < count; id++)
    {
        workers.emplace_back([id]
        {
            try
            {
                worker(id);
            }
            catch (const std::system_error &error)
            {
                std::cerr << "worker " << id << " failed: " << error.what() << std::endl;
            }
        });
    }

    std::cout << count << " workers are listening on udp://localhost:" << kPort << std::endl;
}
