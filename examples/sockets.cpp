#include "kagune.hpp"

#include <iostream>

int main()
{
    auto listener = kagune::net::tcp::Listener::listen(8080);
    auto socket = kagune::net::udp::UdpSocket::bind(8081);

    std::cout << "tcp fd: " << listener.fd() << std::endl;
    std::cout << "udp fd: " << socket.fd() << std::endl;
}
