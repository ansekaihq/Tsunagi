#include "tsunagi/core/loop.hpp"

#include "tsunagi/core/buffer_ring.hpp"

#include <sched.h>
#include <sys/socket.h>
#include <sys/eventfd.h>
#include <sys/uio.h>

#include <unistd.h>

#include <cerrno>
#include <system_error>
#include <utility>

/**
 * Usings
 */
using Loop = tsunagi::Loop;
using Completion = tsunagi::detail::Completion;

/**
 * Constants
 */
constexpr unsigned kCqMultiplier = 4; // Multi shot operations make more CQEs than SQEs
constexpr unsigned kSqThreadIdle = 1000; // Milliseconds before the SQ thread sleeps
constexpr unsigned kRegisteredRegions = 2;
constexpr int kReceiveRegion = 0;
constexpr int kWriteRegion = 1;

Loop::Loop(const LoopOptions &options)
    : options_(options), running_(false), stopping_(false), pending_(0), wake_fd_(-1), waker_(*this)
{
    // Memory of the ring is allocated near the CPU when the thread is already there
    if (options_.cpu >= 0)
    {
        cpu_set_t cpus;
        CPU_ZERO(&cpus);
        CPU_SET(options_.cpu, &cpus);

        if (::sched_setaffinity(0, sizeof(cpus), &cpus) < 0)
        {
            throw std::system_error(errno, std::system_category(), "sched_setaffinity");
        }
    }

    io_uring_params params{};
    params.flags = IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_SUBMIT_ALL | IORING_SETUP_CQSIZE;
    params.cq_entries = options_.entries * kCqMultiplier;

    // The kernel thread can't run the work of this thread, so they can't be used together
    if (options_.submit_mode == SubmitMode::Sqpoll)
    {
        params.flags |= IORING_SETUP_SQPOLL;
        params.sq_thread_idle = kSqThreadIdle;
    }
    else
    {
        params.flags |= IORING_SETUP_DEFER_TASKRUN | IORING_SETUP_TASKRUN_FLAG;
    }

    int ret = io_uring_queue_init_params(options_.entries, &ring_, &params);
    if (ret < 0)
    {
        throw std::system_error(-ret, std::system_category(), "io_uring_queue_init_params");
    }

    // Destructor does not run if the constructor throws
    try
    {
        // Only an optimization, the ring works the same without it
        io_uring_register_ring_fd(&ring_);

        if (options_.file_mode == FileMode::Fixed)
        {
            ret = io_uring_register_files_sparse(&ring_, options_.fixed_files);
            if (ret < 0)
            {
                throw std::system_error(-ret, std::system_category(), "io_uring_register_files_sparse");
            }
        }

        if (options_.napi_mode == NapiMode::BusyPoll)
        {
            io_uring_napi napi{};
            napi.busy_poll_to = options_.busy_poll_us;
            napi.prefer_busy_poll = 1;

            ret = io_uring_register_napi(&ring_, &napi);
            if (ret < 0)
            {
                throw std::system_error(-ret, std::system_category(), "io_uring_register_napi");
            }
        }

        buffers_ = std::make_unique<detail::BufferRing>(ring_, options_.buffer_count, options_.buffer_size,
                                                        options_.huge_page_mode, options_.buffer_mode);
        write_pool_ = std::make_unique<detail::WritePool>(options_);

        if (options_.registered_buffers)
        {
            iovec regions[] = {{buffers_->data(), buffers_->size()}, {write_pool_->data(), write_pool_->size()}};

            ret = io_uring_register_buffers(&ring_, regions, kRegisteredRegions);
            if (ret < 0)
            {
                throw std::system_error(-ret, std::system_category(), "io_uring_register_buffers");
            }
        }

        // A blocking eventfd, the ring waits on it without a thread
        wake_fd_ = ::eventfd(0, EFD_CLOEXEC);
        if (wake_fd_ < 0)
        {
            throw std::system_error(errno, std::system_category(), "eventfd");
        }

        waker_.arm();
    }
    catch (...)
    {
        if (wake_fd_ >= 0)
        {
            ::close(wake_fd_);
        }

        write_pool_.reset();
        buffers_.reset();
        io_uring_queue_exit(&ring_);
        throw;
    }
}

Loop::~Loop()
{
    // Closes that wait in the queue run now, an FD closed through the ring must not stay open after its loop
    io_uring_submit(&ring_);

    // Retired operations can hold buffers
    retired_.clear();

    if (options_.registered_buffers)
    {
        io_uring_unregister_buffers(&ring_);
    }

    write_pool_.reset();
    buffers_.reset();
    io_uring_queue_exit(&ring_);
    ::close(wake_fd_);
}

void Loop::Ignorer::complete(int, uint32_t)
{
}

Loop::Waker::Waker(Loop &loop) : loop_(loop), value_(0)
{
}

/**
 * Wait for the next post
 */
void Loop::Waker::arm()
{
    io_uring_prep_read(loop_.get_sqe(this), loop_.wake_fd_, &value_, sizeof(value_), 0);
}

/**
 * Move the posted functions to the ticks
 */
void Loop::Waker::complete(int, uint32_t)
{
    {
        std::lock_guard lock(loop_.posted_mutex_);

        for (auto &fn : loop_.posted_)
        {
            loop_.next_ticks_.push_back(std::move(fn));
        }

        loop_.posted_.clear();
    }

    arm();
}

/**
 * Run until stop or no work left
 */
void Loop::run()
{
    running_ = true;
    stopping_ = false;

    while (running_ && (has_work() || !next_ticks_.empty()))
    {
        wait();
    }

    running_ = false;
    stopping_ = false;
}

/**
 * Stop the run
 */
void Loop::stop()
{
    stopping_ = running_;
    running_ = false;
}

/**
 * Queue a function for the next iteration
 */
void Loop::next_tick(std::function<void()> fn)
{
    next_ticks_.push_back(std::move(fn));
}

/**
 * Run the function on the thread of the loop
 */
void Loop::post(std::function<void()> fn)
{
    // The wake is written under the lock too: the loop can take the function as soon as the lock is free and whoever waited for it
    // may destroy the loop right after, so nothing of the loop is touched once the lock is let go
    std::lock_guard lock(posted_mutex_);
    uint64_t one = 1;

    posted_.push_back(std::move(fn));

    // The counter of an eventfd only overflows after 2^64 writes, the result has nothing to tell
    [[maybe_unused]] ssize_t written = ::write(wake_fd_, &one, sizeof(one));
}

/**
 * Is something other than the waker in the kernel
 */
bool Loop::has_work() const
{
    return pending_ > 1;
}

/**
 * Get the options
 */
const tsunagi::LoopOptions &Loop::options() const
{
    return options_;
}

/**
 * Get the provided buffers
 */
tsunagi::detail::BufferRing &Loop::buffers()
{
    return *buffers_;
}

/**
 * Get memory for outgoing data
 */
std::optional<tsunagi::WriteBuffer> Loop::allocate(std::size_t size)
{
    return write_pool_->allocate(size);
}

/**
 * Get the counters of allocate
 */
const tsunagi::WriteStats &Loop::write_stats() const
{
    return write_pool_->stats();
}

/**
 * Get the index of the registered region
 */
int Loop::fixed_index(std::string_view data) const
{
    if (!options_.registered_buffers)
    {
        return -1;
    }

    if (buffers_->contains(data))
    {
        return kReceiveRegion;
    }

    return write_pool_->contains(data) ? kWriteRegion : -1;
}

/**
 * Get an SQE
 */
io_uring_sqe *Loop::get_sqe(Completion *completion)
{
    io_uring_sqe *sqe = io_uring_get_sqe(&ring_);

    // Queue is full, make room and try again
    if (sqe == nullptr)
    {
        int ret = io_uring_submit(&ring_);
        if (ret < 0)
        {
            throw std::system_error(-ret, std::system_category(), "io_uring_submit");
        }

        sqe = io_uring_get_sqe(&ring_);

        // SQ thread empties the queue on its own time
        while (sqe == nullptr && options_.submit_mode == SubmitMode::Sqpoll)
        {
            io_uring_sqring_wait(&ring_);
            sqe = io_uring_get_sqe(&ring_);
        }

        if (sqe == nullptr)
        {
            throw std::system_error(EBUSY, std::system_category(), "io_uring_get_sqe");
        }
    }

    io_uring_sqe_set_data(sqe, completion);
    pending_++;

    return sqe;
}

/**
 * Cancel an operation
 */
void Loop::cancel(Completion *completion)
{
    io_uring_prep_cancel(get_sqe(&ignorer_), completion, 0);
}

/**
 * Close a direct descriptor
 */
void Loop::close_fixed(int index, bool reset)
{
    // A direct descriptor has no FD for setsockopt, the ring sets the option right before the close
    if (reset)
    {
        static const linger kReset{1, 0};
        io_uring_sqe *sqe = get_sqe(&ignorer_);

        io_uring_prep_cmd_sock(sqe, SOCKET_URING_OP_SETSOCKOPT, index, SOL_SOCKET, SO_LINGER, const_cast<linger *>(&kReset), sizeof(kReset));

        // Hard link, an old kernel that can't set it still closes
        sqe->flags |= IOSQE_FIXED_FILE | IOSQE_IO_HARDLINK;
    }

    io_uring_prep_close_direct(get_sqe(&ignorer_), index);
}

/**
 * Close an FD through the ring
 */
void Loop::close_fd(int fd)
{
    io_uring_prep_close(get_sqe(&ignorer_), fd);
}

/**
 * Keep a completion alive
 */
void Loop::retire(std::unique_ptr<Completion> completion)
{
    Completion *key = completion.get();
    retired_.emplace(key, std::move(completion));
}

/**
 * Free a retired completion
 */
void Loop::release(Completion *completion)
{
    retired_.erase(completion);
}

/**
 * Submit and dispatch
 */
void Loop::wait()
{
    run_ticks();

    // Ticks and stop must not wait for the kernel, and nothing will come without pending operations
    unsigned wait_nr = (next_ticks_.empty() && has_work() && !stopping_) ? 1 : 0;

    int ret = io_uring_submit_and_wait(&ring_, wait_nr);
    if (ret < 0 && ret != -EINTR && ret != -EAGAIN && ret != -EBUSY)
    {
        throw std::system_error(-ret, std::system_category(), "io_uring_submit_and_wait");
    }

    reap();
}

/**
 * Run the queued ticks, ticks queued by them wait for the next iteration
 */
void Loop::run_ticks()
{
    for (std::size_t count = next_ticks_.size(); count > 0; count--)
    {
        auto tick = std::move(next_ticks_.front());
        next_ticks_.pop_front();

        tick();
    }
}

/**
 * Dispatch ready CQEs
 */
void Loop::reap()
{
    unsigned head;
    io_uring_cqe *cqe;

    io_uring_for_each_cqe(&ring_, head, cqe)
    {
        auto *completion = static_cast<Completion *>(io_uring_cqe_get_data(cqe));
        int res = cqe->res;
        uint32_t flags = cqe->flags;

        // Consume before the call, so an exception can't dispatch the same CQE twice
        io_uring_cqe_seen(&ring_, cqe);

        if (!(flags & IORING_CQE_F_MORE))
        {
            pending_--;
        }

        completion->complete(res, flags);
    }
}
