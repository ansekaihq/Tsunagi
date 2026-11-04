#include "core/loop.hpp"

#include <cerrno>
#include <system_error>
#include <utility>

/**
 * Usings
 */
using Loop = kagune::Loop;
using Completion = kagune::detail::Completion;

/**
 * Constants
 */
constexpr unsigned kCqMultiplier = 4; // Multi shot operations make more CQEs than SQEs

Loop::Loop(unsigned entries, unsigned buffer_count, unsigned buffer_size, HugePageMode huge_page_mode) : running_(false), stopping_(false), pending_(0)
{
    io_uring_params params{};
    params.flags = IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_DEFER_TASKRUN | IORING_SETUP_TASKRUN_FLAG |
                   IORING_SETUP_SUBMIT_ALL | IORING_SETUP_CQSIZE;
    params.cq_entries = entries * kCqMultiplier;

    int ret = io_uring_queue_init_params(entries, &ring_, &params);
    if (ret < 0)
    {
        throw std::system_error(-ret, std::system_category(), "io_uring_queue_init_params");
    }

    // Destructor does not run if the constructor throws
    try
    {
        buffers_ = std::make_unique<detail::BufferRing>(ring_, buffer_count, buffer_size, huge_page_mode);
    }
    catch (...)
    {
        io_uring_queue_exit(&ring_);
        throw;
    }
}

Loop::~Loop()
{
    // Retired operations can hold buffers
    retired_.clear();
    buffers_.reset();
    io_uring_queue_exit(&ring_);
}

void Loop::Canceller::complete(int, uint32_t)
{
}

/**
 * Run until stop or no work left
 */
void Loop::run()
{
    running_ = true;
    stopping_ = false;

    while (running_ && (pending_ > 0 || !next_ticks_.empty()))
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
 * Get the provided buffers
 */
kagune::detail::BufferRing &Loop::buffers()
{
    return *buffers_;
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
    io_uring_prep_cancel(get_sqe(&canceller_), completion, 0);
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
    unsigned wait_nr = (next_ticks_.empty() && pending_ > 0 && !stopping_) ? 1 : 0;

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
