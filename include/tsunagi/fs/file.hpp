#pragma once

#include "tsunagi/core/loop.hpp"
#include "tsunagi/core/write_pool.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace tsunagi::fs
{
    // Count of bytes or the reason of the failure
    using IoResult = std::expected<std::size_t, std::error_code>;
    using IoCallback = std::function<void(IoResult)>;

    // Nothing to report but the failure
    using DoneResult = std::expected<void, std::error_code>;
    using DoneCallback = std::function<void(DoneResult)>;

    struct OpenOptions
    {
        bool read = true;
        bool write = false;
        bool create = false;    // Create the file if it isn't there
        bool exclusive = false; // With create, fail if it is already there
        bool truncate = false;
        bool directory = false; // Open a folder, only to sync what is in it
        unsigned permissions = 0644;
        bool no_follow = false; // Fail if the path itself is a symlink, the folders before it can still be ones
    };

    struct FileStatus
    {
        uint64_t size = 0;
        bool directory = false;
    };

    using StatusResult = std::expected<FileStatus, std::error_code>;
    using StatusCallback = std::function<void(StatusResult)>;

    class File;

    using OpenResult = std::expected<File, std::error_code>;
    using OpenCallback = std::function<void(OpenResult)>;

    namespace detail
    {
        class FileOperation;
    } // namespace detail

    // A file of the loop, every call goes through the ring and many can run at the same time
    // Destroying the file stops what is still running, the kernel can't touch freed memory after that
    class File
    {
    public:
        // Take ownership of an FD, a file that doesn't own it leaves it open at the end
        // An FD that more loops share is borrowed by a file on each of them, its owner keeps it open for all of them
        File(tsunagi::Loop &loop, int fd, bool owned = true);

        // Move
        File(File &&other) noexcept;
        File &operator=(File &&other) noexcept;

        // Destructor, closes an owned FD
        ~File();

        // Open a file
        static void open(tsunagi::Loop &loop, std::string path, OpenOptions options, OpenCallback callback);

        // Fill the buffer from an offset, it stops early only at the end of the file
        // The buffer must stay alive until the callback
        void read(uint64_t offset, std::span<char> buffer, IoCallback callback);

        // Write all of the data at an offset, the data must stay alive until the callback
        void write(uint64_t offset, std::string_view data, IoCallback callback);

        // Write a buffer of the write pool, the file keeps it until the end
        void write(uint64_t offset, tsunagi::WriteBuffer buffer, IoCallback callback);

        // Wait until what was written before is on the disk, data_only skips the times of the file when the size stays the same
        void sync(DoneCallback callback, bool data_only = true);

        // Get the FD, -1 if the file was moved away
        int fd() const;

        // Get the count of calls that didn't finish yet
        std::size_t pending() const;

    private:
        friend class detail::FileOperation;

        struct State;

        // Both writes end here, owner is empty when the caller keeps the data alive
        void write(uint64_t offset, std::string_view data, tsunagi::WriteBuffer owner, IoCallback callback);

        std::unique_ptr<State> state_;
    };

    // Delete a file, or an empty folder with folder
    void remove(tsunagi::Loop &loop, std::string path, DoneCallback callback, bool folder = false);

    // Rename a file, a file that is already at the new name is replaced in one step
    void rename(tsunagi::Loop &loop, std::string from, std::string to, DoneCallback callback);

    // Create a folder
    void make_directory(tsunagi::Loop &loop, std::string path, DoneCallback callback, unsigned permissions = 0755);

    // Get the size of a file, and if it is a folder
    void status(tsunagi::Loop &loop, std::string path, StatusCallback callback);
} // namespace tsunagi::fs
