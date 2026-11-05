#include "kagune/kagune.hpp"

#include <chrono>
#include <cstddef>
#include <iostream>

using kagune::net::udp::RecvResult;
using kagune::net::udp::UdpSocket;

/**
 * Constants
 */
constexpr uint16_t kPort = 9001;
constexpr std::size_t kHeaderSize = 14;
constexpr std::size_t kFlagsOffset = 9;
constexpr char kClientFlag = 0x01; // Client ignores packets that still have this flag
constexpr char kPongFlag = 0x02;   // Client waits for a reply to this packet

// Answers sockperf clients and prints the received packets per second
int main()
{
    kagune::Loop loop;

    auto socket = UdpSocket::bind(loop, kPort);

    uint64_t packets = 0;
    auto last_report = std::chrono::steady_clock::now();

    socket.on_recv([&](RecvResult packet)
    {
        if (!packet)
        {
            std::cerr << "recv failed: " << packet.error().message() << std::endl;
            return;
        }

        packets++;

        auto now = std::chrono::steady_clock::now();
        if (now - last_report >= std::chrono::seconds(1))
        {
            std::cout << packets << " packets/s" << std::endl;

            packets = 0;
            last_report = now;
        }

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

    std::cout << "listening on udp://localhost:" << kPort << std::endl;

    loop.run();
}
