#include "kagune.hpp"

#include <iostream>
#include <string>
#include <string_view>
#include <unordered_map>

using kagune::net::tcp::AcceptResult;
using kagune::net::tcp::Listener;
using kagune::net::tcp::RecvResult;
using kagune::net::tcp::Stream;
using kagune::net::tcp::WriteResult;

/**
 * Constants
 */
constexpr uint16_t kPort = 8080;
constexpr std::string_view kHeaderEnd = "\r\n\r\n";
constexpr std::string_view kResponse = "HTTP/1.1 200 OK\r\n"
                                       "Content-Type: text/plain\r\n"
                                       "Content-Length: 13\r\n"
                                       "Connection: close\r\n"
                                       "\r\n"
                                       "Hello, World!";

// A connection and the part of the request that arrived so far
struct Client
{
    Stream stream;
    std::string request;
};

int main()
{
    kagune::Loop loop;

    auto listener = Listener::listen(loop, kPort);

    std::unordered_map<int, Client> clients;

    listener.on_accept([&](AcceptResult result)
    {
        if (!result)
        {
            std::cerr << "accept failed: " << result.error().message() << std::endl;
            return;
        }

        int fd = result->fd();
        auto &client = clients.emplace(fd, Client{std::move(*result), {}}).first->second;

        client.stream.on_recv([&clients, fd](RecvResult data)
        {
            // Connection is closed or failed
            if (!data || data->empty())
            {
                clients.erase(fd);
                return;
            }

            auto &client = clients.at(fd);
            client.request += data->data();

            // A request can arrive in pieces, wait for the end of the headers
            if (client.request.find(kHeaderEnd) == std::string::npos)
            {
                return;
            }

            client.request.clear();

            // Close after the response is sent
            client.stream.write(kResponse, [&clients, fd](WriteResult result)
            {
                // A cancelled write can arrive after the FD is reused
                if (result)
                {
                    clients.erase(fd);
                }
            });
        });
    });

    std::cout << "listening on http://localhost:" << kPort << std::endl;

    loop.run();
}
