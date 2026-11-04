#include "kagune.hpp"

#include <iostream>

int main()
{
    kagune::Loop loop;

    auto listener = kagune::net::tcp::Listener::listen(loop, 8080);

    listener.on_accept([](kagune::net::tcp::AcceptResult stream)
    {
        if (!stream)
        {
            std::cerr << "accept failed: " << stream.error().message() << std::endl;
            return;
        }

        std::cout << "accepted fd: " << stream->fd() << std::endl;
    });

    loop.run();
}
