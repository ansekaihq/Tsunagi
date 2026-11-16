#include "tsunagi/core/operation.hpp"

#include <utility>

/**
 * Usings
 */
using Operation = tsunagi::detail::Operation;

Operation::Operation(Loop &loop, int fd, bool fixed) : loop_(&loop), fd_(fd), fixed_(fixed), armed_(false), cancelled_(false)
{
}

/**
 * Stop an operation
 */
void Operation::stop(std::unique_ptr<Operation> operation)
{
    if (operation && operation->armed_)
    {
        operation->cancelled_ = true;

        Loop *loop = operation->loop_;
        loop->cancel(operation.get());
        loop->retire(std::move(operation));
    }
}

/**
 * Submit the operation
 */
void Operation::arm()
{
    io_uring_sqe *sqe = loop_->get_sqe(this);
    prepare(sqe);

    if (uses_fixed_file())
    {
        sqe->flags |= IOSQE_FIXED_FILE;
    }

    armed_ = true;
}

/**
 * Is the operation in the kernel
 */
bool Operation::armed() const
{
    return armed_;
}

/**
 * Will the operation deliver more results
 */
bool Operation::active() const
{
    return armed_;
}

/**
 * Does the next SQE work on the direct descriptor
 */
bool Operation::uses_fixed_file() const
{
    return fixed_;
}

/**
 * Handle the CQE
 */
void Operation::complete(int res, uint32_t flags)
{
    if (!(flags & IORING_CQE_F_MORE))
    {
        armed_ = false;
    }

    if (!cancelled_)
    {
        finish(res, flags);
        return;
    }

    discard(res, flags);

    if (!armed_)
    {
        loop_->release(this);
    }
}

/**
 * Getters
 */
tsunagi::Loop &Operation::loop() const { return *loop_; }
int Operation::fd() const { return fd_; }
