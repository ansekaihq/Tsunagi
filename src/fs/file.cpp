#include "tsunagi/fs/file.hpp"

#include "tsunagi/core/operation.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <unordered_map>
#include <utility>
#include <variant>

/**
 * Usings
 */
using tsunagi::fs::DoneCallback;
using tsunagi::fs::DoneResult;
using tsunagi::fs::File;
using tsunagi::fs::IoCallback;
using tsunagi::fs::IoResult;
using tsunagi::fs::OpenCallback;
using tsunagi::fs::OpenOptions;
using tsunagi::fs::StatusCallback;

namespace tsunagi::fs::detail
{
    // One call on a file or a path, it finishes once even when the kernel needs many steps for it
    class FileOperation : public tsunagi::detail::Operation
    {
    public:
        enum class Kind
        {
            Read,
            Write,
            Sync,
            Open,
            Remove,
            Rename,
            Folder,
            Status
        };

        FileOperation(tsunagi::Loop &loop, int fd, Kind kind, File::State *owner) : Operation(loop, fd), kind_(kind), owner_(owner)
        {
        }

        Kind kind_;
        File::State *owner_; // Empty for calls on a path, the loop keeps those alive

        uint64_t offset_ = 0;
        char *target_ = nullptr;          // Read
        std::string_view data_;           // Write
        tsunagi::WriteBuffer buffer_ = {}; // Write that owns its data
        std::size_t size_ = 0;
        std::size_t done_ = 0;
        unsigned flags_ = 0;
        unsigned mode_ = 0;
        std::string path_;
        std::string other_path_;
        struct statx status_ = {};

        std::variant<IoCallback, DoneCallback, OpenCallback, StatusCallback> callback_;

    protected:
        void prepare(io_uring_sqe *sqe) override;
        void finish(int res, uint32_t flags) override;
        void discard(int res, uint32_t flags) override;

    private:
        // Hand the result over and free this object, it is gone after the call
        template <typename Callback, typename Result>
        void deliver(Result result);

        // Detach from the owner, the owner frees this object
        void leave();
    };
} // namespace tsunagi::fs::detail

using tsunagi::fs::detail::FileOperation;

struct File::State
{
    tsunagi::Loop *loop;
    int fd;
    bool owned;
    std::unordered_map<FileOperation *, std::unique_ptr<FileOperation>> operations;
};

namespace
{
    std::error_code error_of(int res)
    {
        return std::error_code(-res, std::system_category());
    }

    // Get the length of the next step
    unsigned step(std::size_t left)
    {
        return static_cast<unsigned>(std::min(left, tsunagi::detail::kMaxStep));
    }

    // Start a call on a path, the loop keeps it alive until its last CQE
    template <typename Callback>
    void start_path(tsunagi::Loop &loop, std::unique_ptr<FileOperation> operation, Callback callback)
    {
        operation->callback_ = std::move(callback);
        operation->arm();
        loop.retire(std::move(operation));
    }
} // namespace

/**
 * Fill the SQE
 */
void FileOperation::prepare(io_uring_sqe *sqe)
{
    switch (kind_)
    {
    case Kind::Read:
        io_uring_prep_read(sqe, fd(), target_ + done_, step(size_ - done_), offset_ + done_);
        break;
    case Kind::Write:
        io_uring_prep_write(sqe, fd(), data_.data() + done_, step(size_ - done_), offset_ + done_);
        break;
    case Kind::Sync:
        io_uring_prep_fsync(sqe, fd(), flags_);
        break;
    case Kind::Open:
        io_uring_prep_openat(sqe, AT_FDCWD, path_.c_str(), static_cast<int>(flags_), mode_);
        break;
    case Kind::Remove:
        io_uring_prep_unlinkat(sqe, AT_FDCWD, path_.c_str(), static_cast<int>(flags_));
        break;
    case Kind::Rename:
        io_uring_prep_renameat(sqe, AT_FDCWD, path_.c_str(), AT_FDCWD, other_path_.c_str(), 0);
        break;
    case Kind::Folder:
        io_uring_prep_mkdirat(sqe, AT_FDCWD, path_.c_str(), mode_);
        break;
    case Kind::Status:
        io_uring_prep_statx(sqe, AT_FDCWD, path_.c_str(), 0, STATX_SIZE | STATX_TYPE, &status_);
        break;
    }
}

/**
 * Decode the CQE
 */
void FileOperation::finish(int res, uint32_t)
{
    // The kernel can ask to try again, the call is not over
    if (res == -EAGAIN || res == -EINTR)
    {
        arm();
        return;
    }

    if (kind_ == Kind::Read || kind_ == Kind::Write)
    {
        if (res < 0)
        {
            deliver<IoCallback>(IoResult(std::unexpected(error_of(res))));
            return;
        }

        // Zero is the end of a read, a write that moves nothing would never end
        if (res == 0)
        {
            if (kind_ == Kind::Write)
            {
                deliver<IoCallback>(IoResult(std::unexpected(error_of(-EIO))));
            }
            else
            {
                deliver<IoCallback>(IoResult(done_));
            }

            return;
        }

        done_ += static_cast<std::size_t>(res);

        // A short step is normal near the end of a page or of a very long call, the rest goes in the next SQE
        if (done_ < size_)
        {
            arm();
            return;
        }

        deliver<IoCallback>(IoResult(done_));
        return;
    }

    if (kind_ == Kind::Open)
    {
        if (res < 0)
        {
            deliver<OpenCallback>(tsunagi::fs::OpenResult(std::unexpected(error_of(res))));
            return;
        }

        deliver<OpenCallback>(tsunagi::fs::OpenResult(File(loop(), res)));
        return;
    }

    if (kind_ == Kind::Status)
    {
        if (res < 0)
        {
            deliver<StatusCallback>(tsunagi::fs::StatusResult(std::unexpected(error_of(res))));
            return;
        }

        deliver<StatusCallback>(tsunagi::fs::StatusResult(tsunagi::fs::FileStatus{status_.stx_size, S_ISDIR(status_.stx_mode)}));
        return;
    }

    deliver<DoneCallback>(res < 0 ? DoneResult(std::unexpected(error_of(res))) : DoneResult());
}

/**
 * A stopped call frees its memory with this object, an FD it opened has nobody to close it
 */
void FileOperation::discard(int res, uint32_t)
{
    if (kind_ == Kind::Open && res >= 0)
    {
        ::close(res);
    }
}

/**
 * Hand the result over
 */
template <typename Callback, typename Result>
void FileOperation::deliver(Result result)
{
    // The owner frees this object, so the callback leaves it first
    Callback callback = std::move(std::get<Callback>(callback_));

    leave();

    if (callback)
    {
        callback(std::move(result));
    }
}

/**
 * Detach from the owner
 */
void FileOperation::leave()
{
    if (owner_ == nullptr)
    {
        loop().release(this);
        return;
    }

    owner_->operations.erase(this);
}

File::File(tsunagi::Loop &loop, int fd, bool owned) : state_(std::make_unique<State>(State{&loop, fd, owned, {}}))
{
}

File::File(File &&other) noexcept = default;

File &File::operator=(File &&other) noexcept
{
    if (this != &other)
    {
        File old(std::move(*this));

        state_ = std::move(other.state_);
    }

    return *this;
}

File::~File()
{
    if (!state_)
    {
        return;
    }

    // A call that is still in the kernel waits for its CQE in the loop, its buffer stays alive with it
    for (auto &[key, operation] : state_->operations)
    {
        operation->owner_ = nullptr;
        tsunagi::detail::Operation::stop(std::move(operation));
    }

    state_->operations.clear();

    if (state_->fd >= 0 && state_->owned)
    {
        ::close(state_->fd);
    }
}

/**
 * Open a file
 */
void File::open(tsunagi::Loop &loop, std::string path, OpenOptions options, OpenCallback callback)
{
    unsigned flags = O_CLOEXEC;

    if (options.directory)
    {
        flags |= O_DIRECTORY | O_RDONLY;
    }
    else
    {
        flags |= options.read && options.write ? O_RDWR : options.write ? O_WRONLY : O_RDONLY;
    }

    flags |= (options.create ? O_CREAT : 0) | (options.exclusive ? O_EXCL : 0) | (options.truncate ? O_TRUNC : 0) | (options.no_follow ? O_NOFOLLOW : 0);

    auto operation = std::make_unique<FileOperation>(loop, -1, FileOperation::Kind::Open, nullptr);

    operation->path_ = std::move(path);
    operation->flags_ = flags;
    operation->mode_ = options.permissions;

    start_path(loop, std::move(operation), std::move(callback));
}

/**
 * Fill the buffer from an offset
 */
void File::read(uint64_t offset, std::span<char> buffer, IoCallback callback)
{
    auto operation = std::make_unique<FileOperation>(*state_->loop, state_->fd, FileOperation::Kind::Read, state_.get());
    FileOperation *key = operation.get();

    if (buffer.empty())
    {
        callback(IoResult(0));
        return;
    }

    operation->offset_ = offset;
    operation->target_ = buffer.data();
    operation->size_ = buffer.size();
    operation->callback_ = std::move(callback);

    state_->operations.emplace(key, std::move(operation));
    key->arm();
}

/**
 * Write all of the data at an offset
 */
void File::write(uint64_t offset, std::string_view data, IoCallback callback)
{
    write(offset, data, tsunagi::WriteBuffer(), std::move(callback));
}

void File::write(uint64_t offset, tsunagi::WriteBuffer buffer, IoCallback callback)
{
    std::string_view data = buffer.view();

    write(offset, data, std::move(buffer), std::move(callback));
}

void File::write(uint64_t offset, std::string_view data, tsunagi::WriteBuffer owner, IoCallback callback)
{
    if (data.empty())
    {
        callback(IoResult(0));
        return;
    }

    auto operation = std::make_unique<FileOperation>(*state_->loop, state_->fd, FileOperation::Kind::Write, state_.get());
    FileOperation *key = operation.get();

    operation->offset_ = offset;
    operation->data_ = data;
    operation->buffer_ = std::move(owner); // The view points into it, so the call keeps it until the end
    operation->size_ = data.size();
    operation->callback_ = std::move(callback);

    state_->operations.emplace(key, std::move(operation));
    key->arm();
}

/**
 * Wait until what was written before is on the disk
 */
void File::sync(DoneCallback callback, bool data_only)
{
    auto operation = std::make_unique<FileOperation>(*state_->loop, state_->fd, FileOperation::Kind::Sync, state_.get());
    FileOperation *key = operation.get();

    operation->flags_ = data_only ? IORING_FSYNC_DATASYNC : 0;
    operation->callback_ = std::move(callback);

    state_->operations.emplace(key, std::move(operation));
    key->arm();
}

/**
 * Getters
 */
int File::fd() const { return state_ ? state_->fd : -1; }
std::size_t File::pending() const { return state_ ? state_->operations.size() : 0; }

/**
 * Delete a file
 */
void tsunagi::fs::remove(tsunagi::Loop &loop, std::string path, DoneCallback callback, bool folder)
{
    auto operation = std::make_unique<FileOperation>(loop, -1, FileOperation::Kind::Remove, nullptr);

    operation->path_ = std::move(path);
    operation->flags_ = folder ? AT_REMOVEDIR : 0;

    start_path(loop, std::move(operation), std::move(callback));
}

/**
 * Rename a file
 */
void tsunagi::fs::rename(tsunagi::Loop &loop, std::string from, std::string to, DoneCallback callback)
{
    auto operation = std::make_unique<FileOperation>(loop, -1, FileOperation::Kind::Rename, nullptr);

    operation->path_ = std::move(from);
    operation->other_path_ = std::move(to);

    start_path(loop, std::move(operation), std::move(callback));
}

/**
 * Create a folder
 */
void tsunagi::fs::make_directory(tsunagi::Loop &loop, std::string path, DoneCallback callback, unsigned permissions)
{
    auto operation = std::make_unique<FileOperation>(loop, -1, FileOperation::Kind::Folder, nullptr);

    operation->path_ = std::move(path);
    operation->mode_ = permissions;

    start_path(loop, std::move(operation), std::move(callback));
}

/**
 * Get the size of a file
 */
void tsunagi::fs::status(tsunagi::Loop &loop, std::string path, StatusCallback callback)
{
    auto operation = std::make_unique<FileOperation>(loop, -1, FileOperation::Kind::Status, nullptr);

    operation->path_ = std::move(path);

    start_path(loop, std::move(operation), std::move(callback));
}
