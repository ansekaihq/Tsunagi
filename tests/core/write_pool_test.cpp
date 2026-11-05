#include "kagune/kagune.hpp"
#include "support/loop.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

#include <sys/socket.h>
#include <unistd.h>

#include <deque>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using kagune::Loop;
using kagune::LoopOptions;
using kagune::WriteBuffer;
using kagune::WriteMode;
using kagune::net::Address;
using kagune::net::tcp::Stream;
using kagune::net::tcp::WriteResult;
using kagune::net::udp::RecvResult;
using kagune::net::udp::UdpSocket;
using kagune::test::open_loop;
using kagune::test::port_of;
using kagune::test::random_bytes;
using kagune::test::read_all;
using kagune::test::socket_pair;

namespace
{
    // Two small slots and one of each other size, the heap takes at most 8 KB
    constexpr LoopOptions kTinyPool{.entries = 64,
                                    .buffer_count = 16,
                                    .buffer_size = 2048,
                                    .write_small_count = 2,
                                    .write_medium_count = 1,
                                    .write_large_count = 1,
                                    .write_overflow_limit = 8192};

    constexpr LoopOptions kRegisteredPool{.entries = 64,
                                          .buffer_count = 16,
                                          .buffer_size = 2048,
                                          .write_small_count = 8,
                                          .write_medium_count = 2,
                                          .write_large_count = 0,
                                          .registered_buffers = true};
} // namespace

KAGUNE_TEST(buffer_builds_data_like_a_string)
{
    Loop loop(kTinyPool);

    auto buffer = loop.allocate(100);

    KAGUNE_CHECK(buffer.has_value());
    KAGUNE_CHECK(buffer->pooled());
    KAGUNE_CHECK(buffer->capacity() == kagune::kWriteSmallSize);

    KAGUNE_CHECK(buffer->append("hello "));
    KAGUNE_CHECK(buffer->append("world"));
    KAGUNE_CHECK(buffer->view() == "hello world");

    buffer->data()[0] = 'H';
    KAGUNE_CHECK(buffer->resize(5));
    KAGUNE_CHECK(buffer->view() == "Hello");

    buffer->clear();
    KAGUNE_CHECK(buffer->size() == 0);
}

KAGUNE_TEST(append_refuses_what_does_not_fit)
{
    Loop loop(kTinyPool);

    auto buffer = loop.allocate(10);
    std::string big(kagune::kWriteSmallSize + 1, 'x');

    KAGUNE_CHECK(!buffer->append(big));
    KAGUNE_CHECK(!buffer->resize(big.size()));
    KAGUNE_CHECK(buffer->size() == 0);
}

KAGUNE_TEST(size_picks_the_class)
{
    Loop loop(kTinyPool);

    auto small = loop.allocate(kagune::kWriteSmallSize);
    auto medium = loop.allocate(kagune::kWriteSmallSize + 1);
    auto large = loop.allocate(kagune::kWriteMediumSize + 1);

    KAGUNE_CHECK(small->capacity() == kagune::kWriteSmallSize);
    KAGUNE_CHECK(medium->capacity() == kagune::kWriteMediumSize);
    KAGUNE_CHECK(large->capacity() == kagune::kWriteLargeSize);
}

KAGUNE_TEST(full_class_moves_to_a_bigger_one)
{
    Loop loop(kTinyPool);

    auto first = loop.allocate(10);
    auto second = loop.allocate(10);
    auto third = loop.allocate(10);

    KAGUNE_CHECK(third->pooled());
    KAGUNE_CHECK(third->capacity() == kagune::kWriteMediumSize);
}

KAGUNE_TEST(released_slot_is_used_again)
{
    Loop loop(kTinyPool);
    std::vector<WriteBuffer> held;

    for (int index = 0; index < 4; index++)
    {
        held.push_back(*loop.allocate(10));
    }

    KAGUNE_CHECK(loop.write_stats().pool_allocations == 4);

    held.clear();

    auto again = loop.allocate(10);

    KAGUNE_CHECK(again->pooled());
    KAGUNE_CHECK(loop.write_stats().overflow_allocations == 0);
}

KAGUNE_TEST(full_pool_overflows_to_the_heap)
{
    Loop loop(kTinyPool);
    std::vector<WriteBuffer> held;

    for (int index = 0; index < 4; index++)
    {
        held.push_back(*loop.allocate(10));
    }

    auto overflow = loop.allocate(5000);

    KAGUNE_CHECK(overflow.has_value());
    KAGUNE_CHECK(!overflow->pooled());
    KAGUNE_CHECK(overflow->capacity() == 5000);
    KAGUNE_CHECK(overflow->append("data"));

    KAGUNE_CHECK(loop.write_stats().overflow_allocations == 1);
    KAGUNE_CHECK(loop.write_stats().overflow_bytes == 5000);

    overflow.reset();

    KAGUNE_CHECK(loop.write_stats().overflow_bytes == 0);
}

KAGUNE_TEST(data_bigger_than_a_slot_uses_the_heap)
{
    Loop loop({.entries = 64, .buffer_count = 16, .buffer_size = 2048, .write_small_count = 1, .write_medium_count = 1, .write_large_count = 1});

    auto big = loop.allocate(2 << 20);

    KAGUNE_CHECK(big.has_value());
    KAGUNE_CHECK(!big->pooled());
}

KAGUNE_TEST(overflow_limit_is_a_hard_limit)
{
    Loop loop(kTinyPool);
    std::vector<WriteBuffer> held;

    for (int index = 0; index < 4; index++)
    {
        held.push_back(*loop.allocate(10));
    }

    auto first = loop.allocate(6000);
    auto second = loop.allocate(6000);

    KAGUNE_CHECK(first.has_value());
    KAGUNE_CHECK(!second.has_value());
    KAGUNE_CHECK(loop.write_stats().failed_allocations == 1);

    first.reset();

    KAGUNE_CHECK(loop.allocate(6000).has_value());
}

KAGUNE_TEST(pool_can_be_turned_off)
{
    Loop loop({.entries = 64,
               .buffer_count = 16,
               .buffer_size = 2048,
               .write_small_count = 0,
               .write_medium_count = 0,
               .write_large_count = 0,
               .write_overflow_limit = 1024});

    auto buffer = loop.allocate(100);

    KAGUNE_CHECK(buffer.has_value() && !buffer->pooled());
    KAGUNE_CHECK(!loop.allocate(2000).has_value());
}

KAGUNE_TEST(moved_buffer_is_released_once)
{
    Loop loop(kTinyPool);

    auto buffer = loop.allocate(10);
    buffer->append("abc");

    WriteBuffer moved = std::move(*buffer);

    KAGUNE_CHECK(moved.view() == "abc");
    KAGUNE_CHECK(buffer->size() == 0);

    buffer.reset();

    KAGUNE_CHECK(moved.view() == "abc");

    moved = *loop.allocate(10);
    moved = WriteBuffer();

    for (int index = 0; index < 4; index++)
    {
        KAGUNE_CHECK(loop.allocate(10).has_value());
    }

    KAGUNE_CHECK(loop.write_stats().overflow_allocations == 0);
}

KAGUNE_TEST(pool_data_reaches_the_peer_in_every_mode)
{
    for (WriteMode mode : {WriteMode::Normal, WriteMode::Zctx, WriteMode::ZctxFixed, WriteMode::Coalesced})
    {
        auto owner = open_loop(kRegisteredPool);
        Loop &loop = *owner;
        auto pair = socket_pair();
        Stream stream(loop, pair.server);
        std::string expected;
        std::string result;

        // The memory of every buffer is gone after this block, the stream must keep it
        for (int index = 0; index < 8; index++)
        {
            auto buffer = loop.allocate(4096);
            std::string data = random_bytes(4096, index);

            KAGUNE_CHECK(buffer.has_value());
            KAGUNE_CHECK(buffer->append(data));

            expected += data;
            stream.write(std::move(*buffer), {}, mode);
        }

        std::thread reader([&] { result = read_all(pair.client, expected.size()); });

        loop.run();
        reader.join();

        KAGUNE_CHECK(result == expected);
        KAGUNE_CHECK(stream.pending_bytes() == 0);
        KAGUNE_CHECK(loop.allocate(4096)->pooled());

        ::close(pair.client);
    }
}

KAGUNE_TEST(slot_returns_after_the_write)
{
    Loop loop({.entries = 64, .buffer_count = 16, .buffer_size = 2048, .write_small_count = 1, .write_medium_count = 0, .write_large_count = 0});
    auto pair = socket_pair();
    Stream stream(loop, pair.server);

    auto buffer = loop.allocate(10);
    buffer->append("abc");

    stream.write(std::move(*buffer), {}, WriteMode::Zctx);
    buffer.reset();

    // The kernel still has it, the only slot must not be given to someone else
    KAGUNE_CHECK(!loop.allocate(10)->pooled());

    loop.run();

    KAGUNE_CHECK(loop.allocate(10)->pooled());

    ::close(pair.client);
}

KAGUNE_TEST(heap_buffer_can_be_sent)
{
    auto owner = open_loop({.entries = 64, .buffer_count = 16, .buffer_size = 2048, .write_small_count = 0, .write_medium_count = 0, .write_large_count = 0, .registered_buffers = true});
    Loop &loop = *owner;
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string data = random_bytes(1 << 20);
    std::string result;

    auto buffer = loop.allocate(data.size());
    KAGUNE_CHECK(buffer->append(data));

    // Heap memory is not registered, the mode falls back to the normal zero copy
    stream.write(std::move(*buffer), {}, WriteMode::ZctxFixed);

    std::thread reader([&] { result = read_all(pair.client, data.size()); });

    loop.run();
    reader.join();

    KAGUNE_CHECK(result == data);
    KAGUNE_CHECK(loop.write_stats().overflow_bytes == 0);

    ::close(pair.client);
}

KAGUNE_TEST(closed_stream_frees_its_buffers)
{
    Loop loop(kTinyPool);
    auto pair = socket_pair();
    int cancelled = 0;

    {
        Stream stream(loop, pair.server);

        for (int index = 0; index < 4; index++)
        {
            auto buffer = loop.allocate(10);
            buffer->resize(10);

            stream.write(std::move(*buffer), [&](WriteResult count)
            {
                cancelled += !count.has_value();
            });
        }
    }

    loop.run();

    KAGUNE_CHECK(cancelled > 0);

    for (int index = 0; index < 4; index++)
    {
        KAGUNE_CHECK(loop.allocate(10)->pooled());
    }

    ::close(pair.client);
}

KAGUNE_TEST(udp_sends_pool_data)
{
    for (WriteMode mode : {WriteMode::Normal, WriteMode::Zctx, WriteMode::ZctxFixed})
    {
        auto owner = open_loop(kRegisteredPool);
        Loop &loop = *owner;
        auto server = UdpSocket::bind(loop, 0);
        auto client = UdpSocket::bind(loop, 0);
        std::string received;

        server.on_recv([&](RecvResult packet)
        {
            KAGUNE_CHECK(packet.has_value());

            received = packet->data.data();

            server.close();
            client.close();
        });

        auto buffer = loop.allocate(100);
        buffer->append("from the pool");

        client.send_to(std::move(*buffer), Address("127.0.0.1", port_of(server.fd())), {}, mode);
        loop.run();

        KAGUNE_CHECK(received == "from the pool");
    }
}
