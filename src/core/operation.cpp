#include "core/operation.hpp"

#include <utility>

/**
 * Usings
 */
using Operation = kagune::detail::Operation;

Operation::Operation(Loop &loop, int fd) : loop_(&loop), fd_(fd), armed_(false), cancelled_(false)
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
    prepare(loop_->get_sqe(this));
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
kagune::Loop &Operation::loop() const { return *loop_; }
int Operation::fd() const { return fd_; }
