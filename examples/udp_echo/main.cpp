#include "kagune/kagune.hpp"

#include <iostream>

using kagune::net::udp::RecvResult;
using kagune::net::udp::UdpSocket;

/**
 * Constants
 */
constexpr uint16_t kPort = 9000;

// Sends every packet back to its sender
int main()
{
    kagune::Loop loop;

    auto socket = UdpSocket::bind(loop, kPort);

    socket.on_recv([&socket](RecvResult packet)
                   {
        if (!packet)
        {
            std::cerr << "recv failed: " << packet.error().message() << std::endl;
            return;
        }
        
        // Socket keeps the buffer alive until the packet is sent, so nothing is copied
        socket.send_to(std::move(packet->data), packet->from); });

    std::cout << "listening on udp://localhost:" << kPort << std::endl;

    loop.run();
}
