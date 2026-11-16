#include "tsunagi/tsunagi.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using tsunagi::Buffer;
using tsunagi::BufferMode;
using tsunagi::HugePageMode;
using tsunagi::Loop;
using tsunagi::LoopOptions;
using tsunagi::net::tcp::RecvResult;
using tsunagi::net::tcp::Stream;
using tsunagi::test::random_bytes;
using tsunagi::test::socket_pair;
using tsunagi::test::write_all;

namespace
{
    // Read a kB field of the mapping that has this address
    long mapping_field(const void *address, const std::string &field)
    {
        std::ifstream maps("/proc/self/smaps");
        std::string line;
        auto target = reinterpret_cast<uintptr_t>(address);
        bool inside = false;

        while (std::getline(maps, line))
        {
            unsigned long start;
            unsigned long end;
            char separator;

            if (std::sscanf(line.c_str(), "%lx-%lx%c", &start, &end, &separator) == 3 && separator == ' ')
            {
                inside = target >= start && target < end;
            }
            else if (inside && line.starts_with(field + ":"))
            {
                return std::stol(line.substr(field.size() + 1));
            }
        }

        return -1;
    }

    // Receive into the ring and get the page size of its memory
    long page_size_of(HugePageMode mode)
    {
        Loop loop({.entries = 64, .buffer_count = 16, .buffer_size = 2048, .huge_page_mode = mode});
        auto pair = socket_pair();
        Stream stream(loop, pair.server);
        long page_size = -1;

        write_all(pair.client, "x");
        ::close(pair.client);

        stream.on_recv([&](RecvResult chunk)
        {
            TSUNAGI_CHECK(chunk.has_value());

            if (!chunk->empty())
            {
                page_size = mapping_field(chunk->data().data(), "KernelPageSize");
            }
        });

        loop.run();

        return page_size;
    }
} // namespace

TSUNAGI_TEST(empty_buffer_has_no_data)
{
    Buffer buffer;

    TSUNAGI_CHECK(buffer.empty());
    TSUNAGI_CHECK(buffer.size() == 0);
    TSUNAGI_CHECK(buffer.data().empty());
}

TSUNAGI_TEST(buffer_goes_back_once)
{
    Loop loop({.entries = 64, .buffer_count = 4, .buffer_size = 2048});
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    Buffer kept;

    write_all(pair.client, "abc");

    stream.on_recv([&](RecvResult chunk)
    {
        TSUNAGI_CHECK(chunk.has_value());
        kept = std::move(*chunk);
        stream.close();
    });

    loop.run();

    TSUNAGI_CHECK(kept.data() == "abc");
    TSUNAGI_CHECK(loop.buffers().available() == 3);

    Buffer moved = std::move(kept);

    TSUNAGI_CHECK(moved.data() == "abc");
    TSUNAGI_CHECK(kept.empty());
    TSUNAGI_CHECK(loop.buffers().available() == 3);

    moved = Buffer();

    TSUNAGI_CHECK(loop.buffers().available() == 4);

    ::close(pair.client);
}

TSUNAGI_TEST(mutable_data_changes_the_bytes)
{
    Loop loop({.entries = 64, .buffer_count = 4, .buffer_size = 2048});
    auto pair = socket_pair();
    Stream stream(loop, pair.server);

    write_all(pair.client, "abc");

    stream.on_recv([&](RecvResult chunk)
    {
        TSUNAGI_CHECK(chunk.has_value());

        chunk->mutable_data()[1] = 'X';

        TSUNAGI_CHECK(chunk->data() == "aXc");

        stream.close();
    });

    loop.run();

    ::close(pair.client);
}

TSUNAGI_TEST(incremental_buffers_share_memory)
{
    Loop loop({.entries = 64, .buffer_count = 4, .buffer_size = 4096, .buffer_mode = BufferMode::Incremental});
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::vector<Buffer> held;
    std::string data = random_bytes(1 << 16, 3);
    std::string result;

    // Hold small pieces of one buffer, its memory can't be given back yet
    stream.on_recv([&](RecvResult chunk)
    {
        TSUNAGI_CHECK(chunk.has_value());

        if (chunk->empty())
        {
            stream.close();
            return;
        }

        held.push_back(std::move(*chunk));

        if (held.size() == 3)
        {
            for (const Buffer &buffer : held)
            {
                result += buffer.data();
            }

            held.clear();
        }
    });

    std::thread writer([&]
    {
        for (std::size_t offset = 0; offset < data.size(); offset += 37)
        {
            write_all(pair.client, std::string_view(data).substr(offset, 37));
        }

        ::close(pair.client);
    });

    loop.run();
    writer.join();

    for (const Buffer &buffer : held)
    {
        result += buffer.data();
    }

    held.clear();

    TSUNAGI_CHECK(result == data);
    TSUNAGI_CHECK(loop.buffers().available() == 4);
}

TSUNAGI_TEST(off_mode_uses_normal_pages)
{
    TSUNAGI_CHECK(page_size_of(HugePageMode::Off) == 4);
}

TSUNAGI_TEST(hugetlb_mode_uses_huge_pages)
{
    try
    {
        TSUNAGI_CHECK(page_size_of(HugePageMode::Hugetlb) == 2048);
    }
    catch (const std::system_error &error)
    {
        // An empty pool says ENOMEM, a kernel built without hugetlbfs says EINVAL
        TSUNAGI_CHECK(error.code().value() == ENOMEM || error.code().value() == EINVAL);
        tsunagi::test::skip(error.code().value() == ENOMEM ? "huge page pool is empty" : "the kernel has no huge pages");
    }
}

TSUNAGI_TEST(auto_mode_never_fails_for_an_empty_pool)
{
    long page_size = page_size_of(HugePageMode::Auto);

    TSUNAGI_CHECK(page_size == 4 || page_size == 2048);
}

TSUNAGI_TEST(hugetlb_mode_fails_above_the_pool)
{
    // 32768 x 64 KB is 1024 huge pages, this pool would be 2 GB
    LoopOptions options{.entries = 64, .buffer_count = 32768, .buffer_size = 65536, .huge_page_mode = HugePageMode::Hugetlb};

    try
    {
        Loop loop(options);
        tsunagi::test::skip("huge page pool is bigger than the request");
    }
    catch (const std::system_error &error)
    {
        // A kernel without hugetlbfs refuses every size with EINVAL
        TSUNAGI_CHECK(error.code().value() == ENOMEM || error.code().value() == EINVAL);
    }

    options.huge_page_mode = HugePageMode::Auto;

    Loop loop(options);

    TSUNAGI_CHECK(!loop.buffers().huge_pages());
}

TSUNAGI_TEST(bad_buffer_count_throws)
{
    bool thrown = false;

    try
    {
        Loop loop({.entries = 64, .buffer_count = 3, .buffer_size = 512});
    }
    catch (const std::system_error &)
    {
        thrown = true;
    }

    TSUNAGI_CHECK(thrown);
}
