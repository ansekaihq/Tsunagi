#include "kagune/kagune.hpp"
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
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using kagune::AcceptMode;
using kagune::Buffer;
using kagune::BufferMode;
using kagune::FileMode;
using kagune::Loop;
using kagune::LoopOptions;
using kagune::NapiMode;
using kagune::RecvMode;
using kagune::SubmitMode;
using kagune::WriteMode;
using kagune::net::Address;
using kagune::net::tcp::AcceptCallback;
using kagune::net::tcp::AcceptResult;
using kagune::net::tcp::Listener;
using kagune::net::tcp::RecvResult;
using kagune::net::tcp::Stream;
using kagune::net::tcp::WriteResult;
using kagune::net::udp::UdpSocket;
using kagune::test::connect_to;
using kagune::test::port_of;
using kagune::test::random_bytes;
using kagune::test::read_all;
using kagune::test::write_all;

namespace
{
    // Kernel frees the locked memory of old rings a little later, so a new ring can wait for it
    std::unique_ptr<Loop> open_loop(const LoopOptions &options)
    {
        for (int retry = 0;; retry++)
        {
            try
            {
                return std::make_unique<Loop>(options);
            }
            catch (const std::system_error &error)
            {
                KAGUNE_CHECK(error.code().value() == ENOMEM && retry < 300);
                ::usleep(10000);
            }
        }
    }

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
            KAGUNE_CHECK(accepted.has_value());

            stream.emplace(std::move(*accepted));
            listener.close();

            stream->on_recv([&](RecvResult chunk)
            {
                KAGUNE_CHECK(chunk.has_value());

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
                    KAGUNE_CHECK(count.has_value());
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

        KAGUNE_CHECK(result == data);
        KAGUNE_CHECK(loop.buffers().available() == options.buffer_count);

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
                KAGUNE_CHECK(accepted.has_value());

                streams.push_back(std::make_unique<Stream>(std::move(*accepted)));
                std::size_t index = streams.size() - 1;

                streams[index]->on_recv([&, index](RecvResult chunk)
                {
                    KAGUNE_CHECK(chunk.has_value());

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
                KAGUNE_CHECK(stream == nullptr);
            }

            KAGUNE_CHECK(loop.buffers().available() == options.buffer_count);
        }

        {
            auto owner = open_loop(options);
        Loop &loop = *owner;
            auto listener = Listener::listen(loop, 0, {.accept_mode = kagune::AcceptMode::Single});
            int first = connect_to(port_of(listener.fd()));
            int second = connect_to(port_of(listener.fd()));
            std::vector<Stream> streams;

            AcceptCallback callback = [&](AcceptResult accepted)
            {
                KAGUNE_CHECK(accepted.has_value());
                streams.push_back(std::move(*accepted));

                if (streams.size() == 1)
                {
                    listener.on_accept(callback);
                }
            };

            listener.on_accept(callback);
            loop.run();

            KAGUNE_CHECK(streams.size() == 2);

            std::string blob = random_bytes(1 << 24);
            int cancelled = 0;

            streams[0].write(blob, [&](WriteResult count)
            {
                cancelled += !count.has_value();
            });

            streams.clear();
            loop.run();

            KAGUNE_CHECK(cancelled == 1);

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
            KAGUNE_CHECK(accepted.has_value());

            stream.emplace(std::move(*accepted));
            listener.close();

            stream->on_recv([&](RecvResult chunk)
            {
                KAGUNE_CHECK(chunk.has_value());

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

        KAGUNE_CHECK(result == data);
        KAGUNE_CHECK(loop.buffers().available() == options.buffer_count);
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

        kagune::net::udp::RecvCallback callback = [&](kagune::net::udp::RecvResult packet)
        {
            KAGUNE_CHECK(packet.has_value());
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

            sender.send_to(sent.back(), to, [&](kagune::net::udp::SendResult result)
            {
                KAGUNE_CHECK(result.has_value());
                finished++;
            }, index % 2 ? WriteMode::Zctx : WriteMode::Normal);
        }

        loop.run();

        KAGUNE_CHECK(finished == 200);
        KAGUNE_CHECK(received.size() == 200);

        for (int index = 0; index < 200; index++)
        {
            KAGUNE_CHECK(received[index] == sent[index]);
        }

        KAGUNE_CHECK(loop.buffers().available() == options.buffer_count);
    }

    // Everything goes out in order, with the end of the writes after it
    void file_and_shutdown(const LoopOptions &options)
    {
        auto owner = open_loop(options);
        Loop &loop = *owner;
        auto listener = Listener::listen(loop, 0);
        int client = connect_to(port_of(listener.fd()));
        kagune::Timer timer(loop);
        std::string data = random_bytes(2 << 20, 12);
        std::string head = "head";
        std::string result;
        std::optional<Stream> stream;
        char path[32] = "/tmp/kagune_test_XXXXXX";
        int file = ::mkstemp(path);
        int ticks = 0;

        KAGUNE_CHECK(file >= 0);
        write_all(file, data);

        timer.every(std::chrono::milliseconds(1), [&]
        {
            ticks++;
        });

        listener.on_accept([&](AcceptResult accepted)
        {
            KAGUNE_CHECK(accepted.has_value());

            stream.emplace(std::move(*accepted));
            listener.close();

            stream->write(head);
            stream->send_file(file, 0, data.size());
            stream->shutdown([&](WriteResult status)
            {
                KAGUNE_CHECK(status.has_value());

                stream->close();
                timer.stop();
            });
        });

        std::thread reader([&] { result = read_all(client, data.size() + head.size() + 1); });

        loop.run();
        reader.join();

        KAGUNE_CHECK(result == head + data);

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

KAGUNE_TEST(every_mode_combination_works)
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
