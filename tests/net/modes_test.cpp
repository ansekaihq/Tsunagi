#include "tsunagi/tsunagi.hpp"
#include "support/loop.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

#include <sys/socket.h>
#include <unistd.h>

#include <deque>
#include <functional>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using tsunagi::AcceptMode;
using tsunagi::Buffer;
using tsunagi::BufferMode;
using tsunagi::FileMode;
using tsunagi::Loop;
using tsunagi::LoopOptions;
using tsunagi::NapiMode;
using tsunagi::RecvMode;
using tsunagi::SubmitMode;
using tsunagi::WriteMode;
using tsunagi::net::Address;
using tsunagi::net::tcp::AcceptCallback;
using tsunagi::net::tcp::AcceptResult;
using tsunagi::net::tcp::Listener;
using tsunagi::net::tcp::RecvResult;
using tsunagi::net::tcp::Stream;
using tsunagi::net::tcp::WriteResult;
using tsunagi::net::udp::UdpSocket;
using tsunagi::test::connect_to;
using tsunagi::test::open_loop;
using tsunagi::test::port_of;
using tsunagi::test::random_bytes;
using tsunagi::test::read_all;
using tsunagi::test::write_all;

namespace
{
    // Accept a connection and send everything back
    void echo(const LoopOptions &options, WriteMode mode)
    {
        auto owner = open_loop(options);
        Loop &loop = *owner;
        auto listener = Listener::listen(loop, 0);
        int client = connect_to(port_of(listener.fd()));
        std::string data = random_bytes(2 << 20, 7);
        std::string result;
        std::optional<Stream> stream;
        std::size_t received = 0;
        std::size_t written = 0;
        bool finished = false;

        std::thread writer([&]
        {
            write_all(client, data);
            ::shutdown(client, SHUT_WR);
        });

        std::thread reader([&] { result = read_all(client, data.size()); });

        listener.on_accept([&](AcceptResult accepted)
        {
            TSUNAGI_CHECK(accepted.has_value());

            stream.emplace(std::move(*accepted));
            listener.close();

            stream->on_recv([&](RecvResult chunk)
            {
                TSUNAGI_CHECK(chunk.has_value());

                if (chunk->empty())
                {
                    finished = true;

                    if (written == received)
                    {
                        stream->close();
                    }

                    return;
                }

                received += chunk->size();

                stream->write(std::move(*chunk), [&](WriteResult count)
                {
                    TSUNAGI_CHECK(count.has_value());
                    written += *count;

                    if (finished && written == received)
                    {
                        stream->close();
                    }
                }, mode);
            });
        });

        loop.run();
        writer.join();
        reader.join();

        TSUNAGI_CHECK(result == data);
        TSUNAGI_CHECK(loop.buffers().available() == options.buffer_count);

        ::close(client);
    }

    // Streams close from their callbacks, single accept arms again, nothing stays behind
    void lifecycle(const LoopOptions &options)
    {
        {
            auto owner = open_loop(options);
        Loop &loop = *owner;
            auto listener = Listener::listen(loop, 0);
            std::vector<int> clients;
            std::vector<std::unique_ptr<Stream>> streams;

            for (int index = 0; index < 30; index++)
            {
                clients.push_back(connect_to(port_of(listener.fd())));
            }

            listener.on_accept([&](AcceptResult accepted)
            {
                TSUNAGI_CHECK(accepted.has_value());

                streams.push_back(std::make_unique<Stream>(std::move(*accepted)));
                std::size_t index = streams.size() - 1;

                streams[index]->on_recv([&, index](RecvResult chunk)
                {
                    TSUNAGI_CHECK(chunk.has_value());

                    if (chunk->empty())
                    {
                        streams[index].reset();
                    }
                });

                if (streams.size() == 30)
                {
                    listener.close();
                }
            });

            for (int client : clients)
            {
                write_all(client, "x");
                ::close(client);
            }

            loop.run();

            for (const auto &stream : streams)
            {
                TSUNAGI_CHECK(stream == nullptr);
            }

            TSUNAGI_CHECK(loop.buffers().available() == options.buffer_count);
        }

        {
            auto owner = open_loop(options);
        Loop &loop = *owner;
            auto listener = Listener::listen(loop, 0, {.accept_mode = tsunagi::AcceptMode::Single});
            int first = connect_to(port_of(listener.fd()));
            int second = connect_to(port_of(listener.fd()));
            std::vector<Stream> streams;

            AcceptCallback callback = [&](AcceptResult accepted)
            {
                TSUNAGI_CHECK(accepted.has_value());
                streams.push_back(std::move(*accepted));

                if (streams.size() == 1)
                {
                    listener.on_accept(callback);
                }
            };

            listener.on_accept(callback);
            loop.run();

            TSUNAGI_CHECK(streams.size() == 2);

            std::string blob = random_bytes(1 << 24);
            int cancelled = 0;

            streams[0].write(blob, [&](WriteResult count)
            {
                cancelled += !count.has_value();
            });

            streams.clear();
            loop.run();

            TSUNAGI_CHECK(cancelled == 1);

            ::close(first);
            ::close(second);
        }
    }

    // Small pieces with buffers that stay with the user for a while
    void small_pieces(const LoopOptions &options)
    {
        auto owner = open_loop(options);
        Loop &loop = *owner;
        auto listener = Listener::listen(loop, 0);
        int client = connect_to(port_of(listener.fd()));
        std::string data = random_bytes(1 << 16, 9);
        std::string result;
        std::optional<Stream> stream;
        std::vector<Buffer> held;

        listener.on_accept([&](AcceptResult accepted)
        {
            TSUNAGI_CHECK(accepted.has_value());

            stream.emplace(std::move(*accepted));
            listener.close();

            stream->on_recv([&](RecvResult chunk)
            {
                TSUNAGI_CHECK(chunk.has_value());

                if (chunk->empty())
                {
                    stream->close();
                    return;
                }

                held.push_back(std::move(*chunk));

                if (held.size() > 3)
                {
                    for (const Buffer &buffer : held)
                    {
                        result += buffer.data();
                    }

                    held.clear();
                }
            });
        });

        std::thread writer([&]
        {
            for (std::size_t offset = 0; offset < data.size(); offset += 37)
            {
                write_all(client, std::string_view(data).substr(offset, 37));

                if (offset % 3700 == 0)
                {
                    ::usleep(100);
                }
            }

            ::close(client);
        });

        loop.run();
        writer.join();

        for (const Buffer &buffer : held)
        {
            result += buffer.data();
        }

        held.clear();

        TSUNAGI_CHECK(result == data);
        TSUNAGI_CHECK(loop.buffers().available() == options.buffer_count);
    }

    // Multi shot can't run on incremental buffers, so they use single recvs
    void packets(const LoopOptions &options)
    {
        auto owner = open_loop(options);
        Loop &loop = *owner;
        auto sender = UdpSocket::bind(loop, 0);
        auto receiver = UdpSocket::bind(loop, 0);
        Address to("127.0.0.1", port_of(receiver.fd()));
        bool incremental = options.buffer_mode == BufferMode::Incremental;
        RecvMode mode = incremental ? RecvMode::Single : RecvMode::Multishot;
        std::deque<std::string> sent;
        std::vector<std::string> received;
        int finished = 0;

        tsunagi::net::udp::RecvCallback callback = [&](tsunagi::net::udp::RecvResult packet)
        {
            TSUNAGI_CHECK(packet.has_value());
            received.emplace_back(packet->data.data());

            if (received.size() == 200)
            {
                receiver.close();
            }
            else if (incremental)
            {
                receiver.on_recv(callback, mode);
            }
        };

        receiver.on_recv(callback, mode);

        for (int index = 0; index < 200; index++)
        {
            sent.push_back("packet" + std::to_string(index));

            sender.send_to(sent.back(), to, [&](tsunagi::net::udp::SendResult result)
            {
                TSUNAGI_CHECK(result.has_value());
                finished++;
            }, index % 2 ? WriteMode::Zctx : WriteMode::Normal);
        }

        loop.run();

        TSUNAGI_CHECK(finished == 200);
        TSUNAGI_CHECK(received.size() == 200);

        for (int index = 0; index < 200; index++)
        {
            TSUNAGI_CHECK(received[index] == sent[index]);
        }

        TSUNAGI_CHECK(loop.buffers().available() == options.buffer_count);
    }

    // Everything goes out in order, with the end of the writes after it
    void file_and_shutdown(const LoopOptions &options)
    {
        auto owner = open_loop(options);
        Loop &loop = *owner;
        auto listener = Listener::listen(loop, 0);
        int client = connect_to(port_of(listener.fd()));
        tsunagi::Timer timer(loop);
        std::string data = random_bytes(2 << 20, 12);
        std::string head = "head";
        std::string result;
        std::optional<Stream> stream;
        char path[32] = "/tmp/tsunagi_test_XXXXXX";
        int file = ::mkstemp(path);
        int ticks = 0;

        TSUNAGI_CHECK(file >= 0);
        write_all(file, data);

        timer.every(std::chrono::milliseconds(1), [&]
        {
            ticks++;
        });

        listener.on_accept([&](AcceptResult accepted)
        {
            TSUNAGI_CHECK(accepted.has_value());

            stream.emplace(std::move(*accepted));
            listener.close();

            stream->write(head);
            stream->send_file(file, 0, data.size());
            stream->shutdown([&](WriteResult status)
            {
                TSUNAGI_CHECK(status.has_value());

                stream->close();
                timer.stop();
            });
        });

        std::thread reader([&] { result = read_all(client, data.size() + head.size() + 1); });

        loop.run();
        reader.join();

        TSUNAGI_CHECK(result == head + data);

        ::close(client);
        ::close(file);
        ::unlink(path);
    }

    void run_all(LoopOptions options)
    {
        for (WriteMode mode : {WriteMode::Normal, WriteMode::Zctx, WriteMode::ZctxFixed, WriteMode::Coalesced})
        {
            echo(options, mode);
        }

        lifecycle(options);
        small_pieces(options);
        packets(options);
        file_and_shutdown(options);
    }
} // namespace

TSUNAGI_TEST(every_mode_combination_works)
{
    for (FileMode file_mode : {FileMode::Normal, FileMode::Fixed})
    {
        for (BufferMode buffer_mode : {BufferMode::Fixed, BufferMode::Incremental})
        {
            for (SubmitMode submit_mode : {SubmitMode::Normal, SubmitMode::Sqpoll})
            {
                for (NapiMode napi_mode : {NapiMode::Off, NapiMode::BusyPoll})
                {
                    for (bool registered_buffers : {false, true})
                    {
                        run_all({.entries = 256,
                                 .buffer_count = 64,
                                 .buffer_size = 4096,
                                 .fixed_files = 4096,
                                 .write_small_count = 16,
                                 .write_medium_count = 2,
                                 .write_large_count = 0,
                                 .registered_buffers = registered_buffers,
                                 .buffer_mode = buffer_mode,
                                 .file_mode = file_mode,
                                 .submit_mode = submit_mode,
                                 .napi_mode = napi_mode});
                    }
                }
            }
        }
    }
}
