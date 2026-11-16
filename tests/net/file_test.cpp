#include "tsunagi/tsunagi.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdlib>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

using tsunagi::Loop;
using tsunagi::LoopOptions;
using tsunagi::WriteMode;
using tsunagi::net::tcp::Stream;
using tsunagi::net::tcp::WriteResult;
using tsunagi::test::random_bytes;
using tsunagi::test::read_all;
using tsunagi::test::socket_pair;

namespace
{
    constexpr LoopOptions kSmallLoop{.entries = 64, .buffer_count = 16, .buffer_size = 2048};

    // File that is removed at the end of the test
    class TempFile
    {
    public:
        explicit TempFile(const std::string &data)
        {
            fd_ = ::mkstemp(path_);
            TSUNAGI_CHECK(fd_ >= 0);
            tsunagi::test::write_all(fd_, data);
        }

        ~TempFile()
        {
            ::close(fd_);
            ::unlink(path_);
        }

        int fd() const { return fd_; }
        const char *path() const { return path_; }

    private:
        char path_[32] = "/tmp/tsunagi_test_XXXXXX";
        int fd_;
    };
} // namespace

TSUNAGI_TEST(file_by_path_arrives_whole)
{
    std::string data = random_bytes(8 << 20, 4);
    TempFile file(data);
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string result;
    std::size_t sent = 0;

    stream.send_file(file.path(), [&](WriteResult count)
    {
        TSUNAGI_CHECK(count.has_value());
        sent = *count;
    });

    std::thread reader([&] { result = read_all(pair.client, data.size()); });

    loop.run();
    reader.join();

    TSUNAGI_CHECK(sent == data.size());
    TSUNAGI_CHECK(result == data);

    ::close(pair.client);
}

TSUNAGI_TEST(part_of_a_file_is_sent)
{
    std::string data = random_bytes(1 << 16, 5);
    TempFile file(data);
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string result;

    stream.send_file(file.fd(), 1000, 5000, [](WriteResult count)
    {
        TSUNAGI_CHECK(count.has_value() && *count == 5000);
    });

    std::thread reader([&] { result = read_all(pair.client, 5000); });

    loop.run();
    reader.join();

    TSUNAGI_CHECK(result == data.substr(1000, 5000));

    ::close(pair.client);
}

TSUNAGI_TEST(file_takes_its_turn_between_writes)
{
    std::string data = random_bytes(3 << 20, 6);
    TempFile file(data);
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::string head = "head";
    std::string tail = "tail";
    std::string result;

    stream.write(head, {}, WriteMode::Coalesced);
    stream.send_file(file.path());
    stream.write(tail, {}, WriteMode::Coalesced);

    std::thread reader([&] { result = read_all(pair.client, data.size() + 8); });

    loop.run();
    reader.join();

    TSUNAGI_CHECK(result == head + data + tail);

    ::close(pair.client);
}

TSUNAGI_TEST(empty_file_finishes)
{
    TempFile file("");
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    int called = 0;

    stream.send_file(file.path(), [&](WriteResult count)
    {
        TSUNAGI_CHECK(count.has_value() && *count == 0);
        called++;
    });

    loop.run();

    TSUNAGI_CHECK(called == 1);

    ::close(pair.client);
}

TSUNAGI_TEST(short_file_reports_what_it_sent)
{
    TempFile file("12345");
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    std::size_t sent = 0;

    stream.send_file(file.fd(), 0, 100, [&](WriteResult count)
    {
        TSUNAGI_CHECK(count.has_value());
        sent = *count;
    });

    loop.run();

    TSUNAGI_CHECK(sent == 5);
    TSUNAGI_CHECK(stream.pending_bytes() == 0);

    ::close(pair.client);
}

TSUNAGI_TEST(missing_file_throws)
{
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    int error = 0;

    try
    {
        stream.send_file(std::string("/tmp/tsunagi_test_does_not_exist"));
    }
    catch (const std::system_error &thrown)
    {
        error = thrown.code().value();
    }

    TSUNAGI_CHECK(error == ENOENT);

    ::close(pair.client);
}

TSUNAGI_TEST(broken_connection_fails_the_file)
{
    std::string data = random_bytes(8 << 20, 7);
    TempFile file(data);
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    Stream stream(loop, pair.server);
    int errors = 0;

    ::close(pair.client);
    ::usleep(10000);

    stream.send_file(file.path(), [&](WriteResult count)
    {
        errors += !count.has_value();
    });

    loop.run();

    TSUNAGI_CHECK(errors == 1);
    TSUNAGI_CHECK(stream.pending_bytes() == 0);
}

TSUNAGI_TEST(closing_cancels_a_file)
{
    std::string data = random_bytes(32 << 20, 8);
    TempFile file(data);
    Loop loop(kSmallLoop);
    auto pair = socket_pair();
    int cancelled = 0;

    {
        Stream stream(loop, pair.server);

        stream.send_file(file.path(), [&](WriteResult count)
        {
            cancelled += !count.has_value();
        });

        loop.next_tick([&] { loop.stop(); });
        loop.run();
    }

    // The peer never reads, a blocked splice must end too
    ::shutdown(pair.client, SHUT_RDWR);
    loop.run();

    TSUNAGI_CHECK(cancelled == 1);

    ::close(pair.client);
}
