#pragma once

#include "tsunagi/core/buffer_ring.hpp"
#include "tsunagi/core/operation.hpp"

#include <cstdint>

namespace tsunagi::detail
{
    // Base of operations that receive into provided buffers
    class BufferOperation : public Operation, public BufferWaiter
    {
    public:
        BufferOperation(Loop &loop, int fd, bool fixed = false);

        // Destructor
        ~BufferOperation() override;

        // Is the operation waiting for a free buffer
        bool parked() const;

        bool active() const override;
        void resume() override;

    protected:
        // Kernel is out of buffers, data waits in the socket until the user gives some back
        void wait_for_buffer();

        // Stop waiting for a free buffer, nothing wakes the operation up anymore
        void leave_park();

        // Give back the buffer of a stopped operation
        void discard(int res, uint32_t flags) override;

    private:
        bool parked_;
    };
} // namespace tsunagi::detail
