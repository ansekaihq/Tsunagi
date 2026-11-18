#include "tsunagi/core/buffer_operation.hpp"

/**
 * Usings
 */
using BufferOperation = tsunagi::detail::BufferOperation;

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
 * A parked operation continues when a buffer is free
 */
bool BufferOperation::active() const
{
    return armed() || parked_;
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
 * Stop waiting for a free buffer
 */
void BufferOperation::leave_park()
{
    if (parked_)
    {
        parked_ = false;
        loop().buffers().unpark(this);
    }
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
