#include "tsunagi/tsunagi.hpp"

#include <iostream>
#include <string>
#include <string_view>
#include <unordered_map>

using tsunagi::net::tcp::AcceptResult;
using tsunagi::net::tcp::Listener;
using tsunagi::net::tcp::RecvResult;
using tsunagi::net::tcp::Stream;

/**
 * Constants
 */
constexpr uint16_t kPort = 8080;
constexpr unsigned kEntries = 256;
constexpr int kCpu = 0;
constexpr std::string_view kHeaderEnd = "\r\n\r\n";
constexpr std::string_view kResponse = "HTTP/1.1 200 OK\r\n"
                                       "Content-Type: text/plain\r\n"
                                       "Content-Length: 13\r\n"
                                       "Connection: keep-alive\r\n"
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
    // Responses are constants, so the write pool would only waste memory
    tsunagi::Loop loop({.entries = kEntries,
                       .write_small_count = 0,
                       .write_medium_count = 0,
                       .write_large_count = 0,
                       .cpu = kCpu});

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

            // A request can arrive in pieces and a buffer can hold more than one request
            std::size_t end;
            while ((end = client.request.find(kHeaderEnd)) != std::string::npos)
            {
                client.request.erase(0, end + kHeaderEnd.size());
                client.stream.write(kResponse);
            }
        });
    });

    std::cout << "listening on http://localhost:" << kPort << std::endl;

    loop.run();
}
