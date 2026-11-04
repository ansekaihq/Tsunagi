#include "core/operation.hpp"

#include <utility>

/**
 * Usings
 */
using Operation = kagune::detail::Operation;
using BufferOperation = kagune::detail::BufferOperation;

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

    if (fixed_)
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

BufferOperation::BufferOperation(Loop &loop, int fd, bool fixed) : Operation(loop, fd, fixed), parked_(false)
{
}

BufferOperation::~BufferOperation()
{
    if (parked_)
    {
        loop().buffers().unpark(this);
    }
}

/**
 * Is the operation waiting for a free buffer
 */
bool BufferOperation::parked() const
{
    return parked_;
}

/**
 * A buffer is free again
 */
void BufferOperation::resume()
{
    parked_ = false;
    arm();
}

/**
 * Wait for a free buffer
 */
void BufferOperation::wait_for_buffer()
{
    auto &buffers = loop().buffers();

    // Callbacks of earlier CQEs may have done it already, then nobody will wake us up
    if (buffers.available() > 0)
    {
        arm();
        return;
    }

    parked_ = true;
    buffers.park(this);
}

/**
 * Give back the buffer of a stopped operation
 */
void BufferOperation::discard(int res, uint32_t flags)
{
    if (flags & IORING_CQE_F_BUFFER)
    {
        loop().buffers().take(static_cast<uint16_t>(flags >> IORING_CQE_BUFFER_SHIFT), res, flags);
    }
}
