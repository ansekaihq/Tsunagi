#include "kagune.hpp"

#include <iostream>

using kagune::net::udp::RecvResult;
using kagune::net::udp::UdpSocket;

// Sends every packet back to its sender
int main()
{
    kagune::Loop loop;

    auto socket = UdpSocket::bind(loop, 9000);

    socket.on_recv([&socket](RecvResult packet)
    {
        if (!packet)
        {
            std::cerr << "recv failed: " << packet.error().message() << std::endl;
            return;
        }

        std::cout << packet->from.ip() << ":" << packet->from.port() << " " << packet->data.data() << std::endl;

        socket.send_to(packet->data.data(), packet->from);
    });

    loop.run();
}
