#include "kagune.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

#include <sys/socket.h>
#include <unistd.h>

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using kagune::Buffer;
using kagune::Loop;
using kagune::LoopOptions;
using kagune::RecvMode;
using kagune::WriteMode;
using kagune::net::tcp::RecvCallback;
using kagune::net::tcp::RecvResult;
using kagune::net::tcp::Stream;
using kagune::net::tcp::WriteResult;
using kagune::test::random_bytes;
using kagune::test::read_all;
using kagune::test::socket_pair;
using kagune::test::write_all;

namespace
{
    constexpr LoopOptions kSmallLoop{.entries = 64, .buffer_count = 16, .buffer_size = 1024};
    constexpr LoopOptions kTinyRing{.entries = 64, .buffer_count = 4, .buffer_size = 1024};
    constexpr LoopOptions kBigLoop{.entries = 256, .buffer_count = 64, .buffer_size = 4096};

    // Get the error of a function that must throw
    template <typename Function>
    int error_of(Function function)
    {
        try
        {
            function();
        }
        catch (const std::system_error &error)
        {
            return error.code().value();
        }

        return 0;
    }

    // Send everything back and close when the peer is done and all of it is written
    void echo(WriteMode mode, std::size_t size)
    {
        Loop loop(kBigLoop);
        auto pair = socket_pair();
        Stream stream(loop, pair.server);
        std::string data = random_bytes(size, 2);
        std::string result;
        std::size_t received = 0;
        std::size_t written = 0;
        bool finished = false;

        std::thread writer([&]
        {
            write_all(pair.client, data);
            ::shutdown(pair.client, SHUT_WR);
        });

        std::thread reader([&] { result = read_all(pair.client, data.size()); });

        stream.on_recv([&](RecvResult chunk)
        {
            KAGUNE_CHECK(chunk.has_value());

            if (chunk->empty())
            {
                finished = true;

                if (written == received)
                {
                    stream.close();
                }

                return;
            }

            received += chunk->size();

            stream.write(std::move(*chunk), [&](WriteResult count)
            {
                KAGUNE_CHECK(count.has_value());
                written += *count;

                if (finished && written == received)
                {
                    stream.close();
                }
            }, mode);
        });

        loop.run();
        writer.join();
        reader.join();

        KAGUNE_CHECK(result == data);
        KAGUNE_CHECK(loop.buffers().available() == kBigLoop.buffer_count);

        ::close(pair.client);
    }
} // namespace

KAGUNE_TEST(recv_gets_data_and_end)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string received;
    int ends = 0;

    stream.on_recv([&](RecvResult chunk)
    {
        KAGUNE_CHECK(chunk.has_value());

        if (chunk->empty())
        {
            ends++;
        }
        else
        {
            received += chunk->data();
        }
    });

    write_all(pair.client, "hello");
    ::close(pair.client);

    loop.run();

    KAGUNE_CHECK(received == "hello");
    KAGUNE_CHECK(ends == 1);
    KAGUNE_CHECK(loop.buffers().available() == kSmallLoop.buffer_count);
}

KAGUNE_TEST(echo_keeps_data_in_normal_mode)
{
    echo(WriteMode::Normal, 5 << 20);
}

KAGUNE_TEST(echo_keeps_data_in_zctx_mode)
{
    echo(WriteMode::Zctx, 5 << 20);
}

KAGUNE_TEST(echo_keeps_data_in_coalesced_mode)
{
    echo(WriteMode::Coalesced, 5 << 20);
}

KAGUNE_TEST(writes_keep_their_order)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::deque<std::string> chunks;
    std::string expected;
    std::string result;
    std::vector<int> order;

    for (int index = 0; index < 20; index++)
    {
        chunks.push_back(random_bytes(1 << 20, index + 10));
        expected += chunks.back();
    }

    for (int index = 0; index < 20; index++)
    {
        WriteMode mode = index % 2 ? WriteMode::Zctx : WriteMode::Normal;

        stream.write(chunks[index], [&order, index, size = chunks[index].size()](WriteResult count)
        {
            KAGUNE_CHECK(count.has_value());
            KAGUNE_CHECK(*count == size);
            order.push_back(index);
        }, mode);
    }

    std::thread reader([&] { result = read_all(pair.client, expected.size()); });

    loop.run();
    reader.join();

    KAGUNE_CHECK(result == expected);

    for (int index = 0; index < 20; index++)
    {
        KAGUNE_CHECK(order[index] == index);
    }

    ::close(pair.client);
}

KAGUNE_TEST(coalesced_writes_mix_with_normal_writes)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::deque<std::string> chunks;
    std::string expected;
    std::string result;
    std::vector<int> order;

    // More writes than one sendmsg can carry, with empty ones and ones that can't fit the socket buffer
    for (int index = 0; index < 300; index++)
    {
        chunks.push_back(random_bytes(index % 3 == 0 ? 100000 : (index % 3 == 1 ? 0 : 5000), index));
        expected += chunks.back();
    }

    for (int index = 0; index < 300; index++)
    {
        WriteMode mode = index % 7 == 0 ? WriteMode::Normal : WriteMode::Coalesced;

        stream.write(chunks[index], [&order, index, size = chunks[index].size()](WriteResult count)
        {
            KAGUNE_CHECK(count.has_value());
            KAGUNE_CHECK(*count == size);
            order.push_back(index);
        }, mode);
    }

    std::thread reader([&] { result = read_all(pair.client, expected.size()); });

    loop.run();
    reader.join();

    KAGUNE_CHECK(result == expected);
    KAGUNE_CHECK(order.size() == 300);

    for (int index = 0; index < 300; index++)
    {
        KAGUNE_CHECK(order[index] == index);
    }

    ::close(pair.client);
}

KAGUNE_TEST(broken_pipe_fails_the_queue_without_signal)
{
    for (WriteMode mode : {WriteMode::Normal, WriteMode::Zctx})
    {
        Loop loop(kSmallLoop);
        auto pair = socket_pair();
        Stream stream(loop, pair.server);
        std::string blob = random_bytes(1 << 20);
        int errors = 0;
        int successes = 0;

        ::close(pair.client);
        ::usleep(10000);

        for (int index = 0; index < 6; index++)
        {
            stream.write(blob, [&](WriteResult count)
            {
                if (count.has_value())
                {
                    successes++;
                }
                else
                {
                    errors++;
                }
            }, mode);
        }

        loop.run();

        KAGUNE_CHECK(errors + successes == 6);
        KAGUNE_CHECK(errors > 0);
    }
}

KAGUNE_TEST(reset_is_delivered_as_error)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::error_code error;

    linger reset{1, 0};
    KAGUNE_CHECK(::setsockopt(pair.client, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)) == 0);

    stream.on_recv([&](RecvResult chunk)
    {
        KAGUNE_CHECK(!chunk.has_value());
        error = chunk.error();
    });

    ::close(pair.client);
    loop.run();

    KAGUNE_CHECK(error.value() == ECONNRESET);
}

KAGUNE_TEST(single_recv_fires_once)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    int count = 0;

    write_all(pair.client, "abc");

    stream.on_recv([&](RecvResult chunk)
    {
        KAGUNE_CHECK(chunk.has_value() && chunk->data() == "abc");
        count++;
    }, RecvMode::Single);

    loop.run();

    KAGUNE_CHECK(count == 1);

    ::close(pair.client);
}

KAGUNE_TEST(single_recv_can_rearm_from_its_callback)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    int count = 0;

    RecvCallback callback = [&](RecvResult chunk)
    {
        KAGUNE_CHECK(chunk.has_value());

        if (++count == 1)
        {
            write_all(pair.client, "z");
            stream.on_recv(callback, RecvMode::Single);
        }
    };

    write_all(pair.client, "abc");
    stream.on_recv(callback, RecvMode::Single);

    loop.run();

    KAGUNE_CHECK(count == 2);

    ::close(pair.client);
}

KAGUNE_TEST(wrong_calls_fail)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    auto ignore = [](RecvResult) {};

    stream.on_recv(ignore);
    KAGUNE_CHECK(error_of([&] { stream.on_recv(ignore); }) == EALREADY);

    stream.close();
    KAGUNE_CHECK(error_of([&] { stream.on_recv(ignore); }) == EBADF);
    KAGUNE_CHECK(error_of([&] { stream.write("x"); }) == EBADF);

    loop.run();
    ::close(pair.client);
}

KAGUNE_TEST(hoarded_buffers_park_the_recv)
{
    Loop loop(kTinyRing);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string data = random_bytes(1 << 16, 5);
    std::string result;
    std::vector<Buffer> held;

    auto drain = [&]
    {
        for (const Buffer &buffer : held)
        {
            result += buffer.data();
        }

        held.clear();
    };

    stream.on_recv([&](RecvResult chunk)
    {
        KAGUNE_CHECK(chunk.has_value());

        if (chunk->empty())
        {
            stream.close();
            return;
        }

        held.push_back(std::move(*chunk));

        if (held.size() == kTinyRing.buffer_count)
        {
            loop.next_tick(drain);
        }
    });

    std::thread writer([&]
    {
        write_all(pair.client, data);
        ::close(pair.client);
    });

    loop.run();
    writer.join();
    drain();

    KAGUNE_CHECK(result == data);
    KAGUNE_CHECK(loop.buffers().available() == kTinyRing.buffer_count);
}

KAGUNE_TEST(parked_stream_can_be_closed)
{
    Loop loop(kTinyRing);
    auto pair = socket_pair();
    std::vector<Buffer> held;

    {
        Stream stream(loop, pair.server);

        write_all(pair.client, random_bytes(1 << 14));

        stream.on_recv([&](RecvResult chunk)
        {
            KAGUNE_CHECK(chunk.has_value());
            held.push_back(std::move(*chunk));
        });

        loop.run();

        KAGUNE_CHECK(held.size() == kTinyRing.buffer_count);
    }

    held.clear();
    loop.run();

    KAGUNE_CHECK(loop.buffers().available() == kTinyRing.buffer_count);

    ::close(pair.client);
}

KAGUNE_TEST(many_streams_share_a_tiny_ring)
{
    Loop loop({.entries = 256, .buffer_count = 4, .buffer_size = 256});
    std::vector<std::unique_ptr<Stream>> streams;
    std::vector<std::string> received(32);
    int closed = 0;

    for (int index = 0; index < 32; index++)
    {
        auto pair = socket_pair();

        streams.push_back(std::make_unique<Stream>(loop, pair.server));
        write_all(pair.client, random_bytes(8192, index));
        ::close(pair.client);
    }

    for (int index = 0; index < 32; index++)
    {
        streams[index]->on_recv([&, index](RecvResult chunk)
        {
            KAGUNE_CHECK(chunk.has_value());

            if (chunk->empty())
            {
                closed++;
                streams[index].reset();
                return;
            }

            received[index] += chunk->data();
        });
    }

    loop.run();

    KAGUNE_CHECK(closed == 32);

    for (int index = 0; index < 32; index++)
    {
        KAGUNE_CHECK(received[index] == random_bytes(8192, index));
    }

    KAGUNE_CHECK(loop.buffers().available() == 4);
}

KAGUNE_TEST(stream_can_die_in_its_recv_callback)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    auto stream = std::make_unique<Stream>(loop, pair.server);

    write_all(pair.client, "x");
    stream->on_recv([&](RecvResult) { stream.reset(); });

    loop.run();

    KAGUNE_CHECK(stream == nullptr);

    ::close(pair.client);
}

KAGUNE_TEST(stream_can_die_in_its_write_callback)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    auto stream = std::make_unique<Stream>(loop, pair.server);
    int cancelled = 0;

    stream->write("a", [&](WriteResult) { stream.reset(); });
    stream->write("b", [&](WriteResult count)
    {
        KAGUNE_CHECK(!count.has_value());
        KAGUNE_CHECK(count.error().value() == ECANCELED);
        cancelled++;
    });

    loop.run();

    KAGUNE_CHECK(cancelled == 1);

    ::close(pair.client);
}

KAGUNE_TEST(close_cancels_writes_after_the_kernel_leaves)
{
    for (WriteMode mode : {WriteMode::Normal, WriteMode::Zctx})
    {
        Loop loop(kSmallLoop);
        auto pair = socket_pair();
        std::string blob = random_bytes(1 << 24);
        int called = 0;

        {
            Stream stream(loop, pair.server);

            stream.on_recv([](RecvResult) { KAGUNE_CHECK(false); });

            for (int index = 0; index < 3; index++)
            {
                stream.write(blob, [&](WriteResult) { called++; }, mode);
            }

            loop.next_tick([&] { loop.stop(); });
            loop.run();
        }

        loop.run();

        KAGUNE_CHECK(called == 3);
        KAGUNE_CHECK(loop.buffers().available() == kSmallLoop.buffer_count);

        ::close(pair.client);
    }
}

KAGUNE_TEST(loop_can_die_with_a_retired_write)
{
    Loop loop(kTinyRing);
    auto pair = socket_pair();
    auto stream = std::make_unique<Stream>(loop, pair.server);
    std::string blob = random_bytes(1 << 24);

    write_all(pair.client, "x");

    stream->on_recv([&](RecvResult chunk)
    {
        KAGUNE_CHECK(chunk.has_value());

        if (chunk->empty())
        {
            return;
        }

        stream->write(blob, {}, WriteMode::Zctx);
        stream->write(std::move(*chunk));

        loop.next_tick([&]
        {
            stream.reset();
            loop.stop();
        });
    });

    loop.run();

    ::close(pair.client);
}

KAGUNE_TEST(stream_can_move_while_working)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    std::optional<Stream> moved;
    int count = 0;

    {
        Stream stream(loop, pair.server);

        stream.on_recv([&](RecvResult chunk)
        {
            KAGUNE_CHECK(chunk.has_value());

            if (chunk->empty())
            {
                moved->close();
            }
            else
            {
                count++;
            }
        });

        moved.emplace(std::move(stream));
    }

    write_all(pair.client, "q");
    ::close(pair.client);

    loop.run();

    KAGUNE_CHECK(count == 1);
}
