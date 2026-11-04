#include "kagune.hpp"

#include <algorithm>
#include <format>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

using kagune::net::tcp::AcceptResult;
using kagune::net::tcp::Listener;
using kagune::net::tcp::RecvResult;
using kagune::net::tcp::Stream;
using kagune::net::tcp::WriteResult;

/**
 * Constants
 */
constexpr uint16_t kPort = 8080;
constexpr unsigned kEntries = 256; // Rings are locked memory, default size runs out with many threads
constexpr std::string_view kHeaderEnd = "\r\n\r\n";

// A connection and the part of the request that arrived so far
struct Client
{
    Stream stream;
    std::string request;
};

// Build the response of a worker
std::string make_response(unsigned id)
{
    std::string body = std::format("Hello from worker {}\n", id);

    return std::format("HTTP/1.1 200 OK\r\n"
                       "Content-Type: text/plain\r\n"
                       "Content-Length: {}\r\n"
                       "Connection: close\r\n"
                       "\r\n"
                       "{}",
                       body.size(), body);
}

// Every worker has its own loop, listener and clients, so nothing is shared between threads
void worker(unsigned id)
{
    kagune::Loop loop(kEntries);

    // Shared port lets the kernel spread connections between the listeners of workers
    auto listener = Listener::listen(loop, kPort, kagune::AcceptMode::Multishot, kagune::PortMode::Shared);

    std::string response = make_response(id);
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

        client.stream.on_recv([&clients, &response, fd](RecvResult data)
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
            client.stream.write(response, [&clients, fd](WriteResult result)
            {
                // A cancelled write can arrive after the FD is reused
                if (result)
                {
                    clients.erase(fd);
                }
            }, kagune::WriteMode::Zctx);
        }); });

    loop.run();
}

int main()
{
    unsigned count = std::max(std::thread::hardware_concurrency(), 1u);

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
            } });
    }

    std::cout << count << " workers are listening on http://localhost:" << kPort << std::endl;
}
