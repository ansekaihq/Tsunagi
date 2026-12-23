#include "tsunagi/tsunagi.hpp"
#include "support/big_buffer.hpp"
#include "support/test.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using tsunagi::Loop;
using tsunagi::LoopOptions;
using tsunagi::fs::DoneResult;
using tsunagi::fs::File;
using tsunagi::fs::IoResult;
using tsunagi::fs::OpenOptions;
using tsunagi::fs::OpenResult;
using tsunagi::fs::StatusResult;
using tsunagi::test::BigBuffer;

namespace
{
    constexpr LoopOptions kSmallLoop{.entries = 64, .buffer_count = 16, .buffer_size = 2048};

    // A folder that is removed at the end of the test
    class TempFolder
    {
    public:
        TempFolder()
        {
            char pattern[] = "/tmp/tsunagi_fs_XXXXXX";
            TSUNAGI_CHECK(::mkdtemp(pattern) != nullptr);
            path_ = pattern;
        }

        ~TempFolder()
        {
            std::filesystem::remove_all(path_);
        }

        std::string operator/(const std::string &name) const
        {
            return path_ + "/" + name;
        }

    private:
        std::string path_;
    };

    std::string pattern(std::size_t size, char seed)
    {
        std::string data(size, '\0');

        for (std::size_t index = 0; index < size; index++)
        {
            data[index] = static_cast<char>(seed + index * 31 % 251);
        }

        return data;
    }

    File open_now(Loop &loop, const std::string &path, OpenOptions options)
    {
        std::optional<File> opened;

        File::open(loop, path, options, [&](OpenResult result)
        {
            TSUNAGI_CHECK(result.has_value());
            opened.emplace(std::move(*result));
        });

        loop.run();
        TSUNAGI_CHECK(opened.has_value());

        return std::move(*opened);
    }
} // namespace

TSUNAGI_TEST(write_then_read_back)
{
    TempFolder folder;
    Loop loop(kSmallLoop);
    File file = open_now(loop, folder / "a", {.read = true, .write = true, .create = true});
    std::string data = pattern(3 << 20, 7);
    std::string back(data.size(), '\0');
    bool synced = false;

    file.write(0, data, [&](IoResult written)
    {
        TSUNAGI_CHECK(written.has_value() && *written == data.size());

        file.sync([&](DoneResult done)
        {
            TSUNAGI_CHECK(done.has_value());
            synced = true;

            file.read(0, back, [&](IoResult read)
            {
                TSUNAGI_CHECK(read.has_value() && *read == data.size());
            });
        });
    });

    loop.run();

    TSUNAGI_CHECK(synced);
    TSUNAGI_CHECK(back == data);
    TSUNAGI_CHECK(file.pending() == 0);
}

TSUNAGI_TEST(read_stops_at_the_end)
{
    TempFolder folder;
    Loop loop(kSmallLoop);
    File file = open_now(loop, folder / "a", {.read = true, .write = true, .create = true});
    std::string buffer(100, 'x');
    std::size_t count = 999;

    file.write(0, "hello", [&](IoResult) {});
    loop.run();

    file.read(2, buffer, [&](IoResult read) { count = *read; });
    loop.run();

    TSUNAGI_CHECK(count == 3 && buffer.substr(0, 3) == "llo");

    file.read(50, buffer, [&](IoResult read) { count = *read; });
    loop.run();

    TSUNAGI_CHECK(count == 0);
}

TSUNAGI_TEST(a_call_can_move_more_than_four_gigabytes)
{
    TempFolder folder;
    Loop loop(kSmallLoop);
    BigBuffer buffer;
    std::size_t written = 0;
    std::size_t read = 0;

    // The kernel takes these bytes without storing them
    File sink = open_now(loop, "/dev/null", {.write = true});

    sink.write(0, buffer.view(), [&](IoResult count) { written = count.value_or(0); });
    loop.run();

    TSUNAGI_CHECK(written == BigBuffer::kSize);

    // A file of holes with a mark at its end, only a read that keeps its place over every step finds it there
    File file = open_now(loop, folder / "holes", {.read = true, .write = true, .create = true});

    file.write(BigBuffer::kSize - 4, "mark", [&](IoResult) {});
    loop.run();

    file.read(0, std::span<char>(buffer.data(), BigBuffer::kSize), [&](IoResult count) { read = count.value_or(0); });
    loop.run();

    TSUNAGI_CHECK(read == BigBuffer::kSize);
    TSUNAGI_CHECK(std::string_view(buffer.data() + BigBuffer::kSize - 4, 4) == "mark");
}

TSUNAGI_TEST(many_writes_at_once_land_at_their_offsets)
{
    TempFolder folder;
    Loop loop(kSmallLoop);
    File file = open_now(loop, folder / "a", {.read = true, .write = true, .create = true});
    std::vector<std::string> parts;
    int finished = 0;

    for (int index = 0; index < 32; index++)
    {
        parts.push_back(pattern(65536, static_cast<char>(index)));
    }

    // More than the ring holds, the loop submits and makes room by itself
    for (int index = 31; index >= 0; index--)
    {
        file.write(static_cast<uint64_t>(index) * 65536, parts[index], [&](IoResult written)
        {
            TSUNAGI_CHECK(written.has_value() && *written == 65536);
            finished++;
        });
    }

    loop.run();
    TSUNAGI_CHECK(finished == 32);

    std::string back(32 * 65536, '\0');

    file.read(0, back, [&](IoResult read) { TSUNAGI_CHECK(*read == back.size()); });
    loop.run();

    for (int index = 0; index < 32; index++)
    {
        TSUNAGI_CHECK(back.substr(static_cast<std::size_t>(index) * 65536, 65536) == parts[index]);
    }
}

TSUNAGI_TEST(a_pool_buffer_lives_until_the_write_ends)
{
    TempFolder folder;
    Loop loop(kSmallLoop);
    File file = open_now(loop, folder / "a", {.read = true, .write = true, .create = true});
    auto buffer = loop.allocate(4096);

    TSUNAGI_CHECK(buffer.has_value());
    buffer->append(pattern(4096, 3));

    file.write(10, std::move(*buffer), [&](IoResult written) { TSUNAGI_CHECK(*written == 4096); });
    loop.run();

    std::string back(4096, '\0');

    file.read(10, back, [&](IoResult) {});
    loop.run();

    TSUNAGI_CHECK(back == pattern(4096, 3));
}

TSUNAGI_TEST(errors_come_back_as_codes)
{
    TempFolder folder;
    Loop loop(kSmallLoop);
    std::error_code missing;
    std::error_code exists;

    File::open(loop, folder / "nothing", {}, [&](OpenResult result) { missing = result.error(); });
    loop.run();

    File first = open_now(loop, folder / "a", {.write = true, .create = true});

    File::open(loop, folder / "a", {.write = true, .create = true, .exclusive = true}, [&](OpenResult result) { exists = result.error(); });
    loop.run();

    TSUNAGI_CHECK(missing == std::errc::no_such_file_or_directory);
    TSUNAGI_CHECK(exists == std::errc::file_exists);

    File reader = open_now(loop, folder / "a", {.read = true});
    std::error_code denied;

    reader.write(0, "x", [&](IoResult written) { denied = written.error(); });
    loop.run();

    TSUNAGI_CHECK(denied == std::errc::bad_file_descriptor);
}

TSUNAGI_TEST(an_open_can_refuse_a_symlink)
{
    TempFolder folder;
    Loop loop(kSmallLoop);
    std::error_code refused;

    open_now(loop, folder / "real", {.write = true, .create = true});
    std::filesystem::create_symlink(folder / "real", folder / "link");

    // The same path opens without the option, and a real file opens with it
    open_now(loop, folder / "link", {});
    open_now(loop, folder / "real", {.no_follow = true});

    File::open(loop, folder / "link", {.no_follow = true}, [&](OpenResult result) { refused = result.error(); });
    loop.run();

    TSUNAGI_CHECK(refused == std::errc::too_many_symbolic_link_levels);
}

TSUNAGI_TEST(paths_can_be_made_renamed_and_removed)
{
    TempFolder folder;
    Loop loop(kSmallLoop);
    int steps = 0;

    tsunagi::fs::make_directory(loop, folder / "data", [&](DoneResult done)
    {
        TSUNAGI_CHECK(done.has_value());
        steps++;
    });
    loop.run();

    File file = open_now(loop, folder / "data/new", {.write = true, .create = true});

    file.write(0, "twelve bytes", [&](IoResult) {});
    loop.run();

    tsunagi::fs::rename(loop, folder / "data/new", folder / "data/final", [&](DoneResult done)
    {
        TSUNAGI_CHECK(done.has_value());

        tsunagi::fs::status(loop, folder / "data/final", [&](StatusResult status)
        {
            TSUNAGI_CHECK(status.has_value() && status->size == 12 && !status->directory);
            steps++;
        });
    });
    loop.run();

    tsunagi::fs::status(loop, folder / "data", [&](StatusResult status) { TSUNAGI_CHECK(status->directory); });
    tsunagi::fs::status(loop, folder / "data/new", [&](StatusResult status) { TSUNAGI_CHECK(status.error() == std::errc::no_such_file_or_directory); });
    loop.run();

    tsunagi::fs::remove(loop, folder / "data/final", [&](DoneResult done)
    {
        TSUNAGI_CHECK(done.has_value());

        tsunagi::fs::remove(loop, folder / "data", [&](DoneResult gone)
        {
            TSUNAGI_CHECK(gone.has_value());
            steps++;
        }, true);
    });
    loop.run();

    TSUNAGI_CHECK(steps == 3);
    TSUNAGI_CHECK(!std::filesystem::exists(folder / "data"));
}

TSUNAGI_TEST(a_folder_can_be_synced)
{
    TempFolder folder;
    Loop loop(kSmallLoop);
    File directory = open_now(loop, folder / "", {.directory = true});
    bool synced = false;

    directory.sync([&](DoneResult done)
    {
        TSUNAGI_CHECK(done.has_value());
        synced = true;
    }, false);
    loop.run();

    TSUNAGI_CHECK(synced);
}

TSUNAGI_TEST(a_dropped_file_stops_its_calls_safely)
{
    TempFolder folder;
    Loop loop(kSmallLoop);
    bool called = false;

    {
        File file = open_now(loop, folder / "a", {.read = true, .write = true, .create = true});
        std::string data = pattern(8 << 20, 1);

        // The data dies with this scope, the kernel must not read it after the stop
        for (int index = 0; index < 8; index++)
        {
            file.write(static_cast<uint64_t>(index) << 23, data, [&](IoResult) { called = true; });
        }
    }

    loop.run();

    TSUNAGI_CHECK(!called);
}

TSUNAGI_TEST(a_callback_can_drop_its_own_file)
{
    TempFolder folder;
    Loop loop(kSmallLoop);
    auto file = std::make_unique<File>(open_now(loop, folder / "a", {.read = true, .write = true, .create = true}));
    int calls = 0;

    file->write(0, "first", [&](IoResult)
    {
        calls++;
        file.reset();
    });
    file->sync([&](DoneResult) { calls++; });
    loop.run();

    TSUNAGI_CHECK(calls == 1 && !file);
}

TSUNAGI_TEST(a_moved_file_keeps_working)
{
    TempFolder folder;
    Loop loop(kSmallLoop);
    File first = open_now(loop, folder / "a", {.read = true, .write = true, .create = true});
    std::size_t written = 0;

    first.write(0, "moved", [&](IoResult count) { written = *count; });

    File second(std::move(first));

    loop.run();

    TSUNAGI_CHECK(written == 5 && first.fd() == -1 && second.fd() >= 0 && second.pending() == 0);
}

TSUNAGI_TEST(two_loops_share_one_file)
{
    TempFolder folder;
    Loop owner_loop(kSmallLoop);
    File owner = open_now(owner_loop, folder / "a", {.read = true, .write = true, .create = true});
    std::string first = pattern(4096, 1);
    std::string second = pattern(4096, 2);
    std::size_t written = 0;

    // Another thread writes through its own ring, the owner keeps the FD open
    std::thread other([&]
    {
        Loop loop(kSmallLoop);
        File borrowed(loop, owner.fd(), false);

        borrowed.write(4096, second, [&](IoResult count) { written = *count; });
        loop.run();
    });

    other.join();

    owner.write(0, first, [&](IoResult) {});
    owner_loop.run();

    std::string back(8192, '\0');

    owner.read(0, back, [&](IoResult read) { TSUNAGI_CHECK(*read == back.size()); });
    owner_loop.run();

    TSUNAGI_CHECK(written == 4096 && back == first + second);
    TSUNAGI_CHECK(::fcntl(owner.fd(), F_GETFD) >= 0);
}
