#include "tsunagi/tsunagi.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <iostream>
#include <system_error>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

using tsunagi::net::udp::RecvResult;
using tsunagi::net::udp::UdpSocket;

/**
 * Constants
 */
constexpr uint16_t kPort = 9001;
constexpr unsigned kMaxWorkers = 16;
constexpr unsigned kEntries = 1024;
constexpr unsigned kBufferCount = 1024;
constexpr unsigned kBufferSize = 512; // Sockperf packets are small, this keeps the ring inside the CPU cache
constexpr std::size_t kHeaderSize = 14;
constexpr std::size_t kFlagsOffset = 9;
constexpr char kClientFlag = 0x01; // Client ignores packets that still have this flag
constexpr char kPongFlag = 0x02;   // Client waits for a reply to this packet

// Packets of all workers since the last report
std::atomic<uint64_t> g_packets{0};

// Answers sockperf clients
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

    uint64_t packets = 0;

    socket.on_recv([&](RecvResult packet)
    {
        if (!packet)
        {
            std::cerr << "recv failed: " << packet.error().message() << std::endl;
            return;
        }

        packets++;

        if (packet->data.size() < kHeaderSize)
        {
            return;
        }

        char &flags = packet->data.mutable_data()[kFlagsOffset];
        if (!(flags & kPongFlag))
        {
            return;
        }

        // Change the flag in place and send the same memory back
        flags &= ~kClientFlag;
        socket.send_to(std::move(packet->data), packet->from);
    });

    // Workers keep their own counter, a shared one would slow down every packet
    tsunagi::Timer publish(loop);

    publish.every(100ms, [&]
    {
        g_packets.fetch_add(packets, std::memory_order_relaxed);
        packets = 0;
    });

    // The first worker prints the total
    tsunagi::Timer report(loop);

    if (id == 0)
    {
        report.every(1s, []
        {
            std::cout << g_packets.exchange(0, std::memory_order_relaxed) << " packets/s" << std::endl;
        });
    }

    loop.run();
}

// Answers sockperf clients and prints the received packets per second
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
