#include "kagune.hpp"

#include <iostream>
#include <unordered_map>

using kagune::net::tcp::AcceptResult;
using kagune::net::tcp::Listener;
using kagune::net::tcp::RecvResult;
using kagune::net::tcp::Stream;

// Sends everything back to the client
int main()
{
    kagune::Loop loop;

    auto listener = Listener::listen(loop, 8080);

    std::unordered_map<int, Stream> clients;

    listener.on_accept([&](AcceptResult result)
    {
        if (!result)
        {
            std::cerr << "accept failed: " << result.error().message() << std::endl;
            return;
        }

        int fd = result->fd();
        auto &stream = clients.emplace(fd, std::move(*result)).first->second;

        stream.on_recv([&clients, fd](RecvResult data)
        {
            // Connection is closed or failed
            if (!data || data->empty())
            {
                clients.erase(fd);
                return;
            }

            clients.at(fd).write(data->data());
        });
    });

    loop.run();
}
