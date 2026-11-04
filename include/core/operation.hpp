#pragma once

#include "core/loop.hpp"

#include <cstdint>
#include <memory>

namespace kagune::detail
{
    // Base of socket operations, subclasses prepare SQEs and decode results
    // They don't know how results reach the user, so callbacks are not the only possible API
    class Operation : public Completion
    {
    public:
        Operation(Loop &loop, int fd, bool fixed = false);

        // Stop an operation that its owner gave up, the loop keeps it until its last CQE if the kernel still has it
        static void stop(std::unique_ptr<Operation> operation);

        // Submit the operation
        void arm();

        // Is the operation in the kernel
        bool armed() const;

        void complete(int res, uint32_t flags) override;

    protected:
        // Fill the SQE
        virtual void prepare(io_uring_sqe *sqe) = 0;

        // Decode a CQE, this object can be destroyed during the call if armed() is false
        virtual void finish(int res, uint32_t flags) = 0;

        // Free what a CQE of a stopped operation carries
        virtual void discard(int res, uint32_t flags) = 0;

        Loop &loop() const;
        int fd() const;

    private:
        Loop *loop_;
        int fd_;
        bool fixed_; // FD is a direct descriptor
        bool armed_;
        bool cancelled_;
    };

    // Base of operations that receive into provided buffers
    class BufferOperation : public Operation, public BufferWaiter
    {
    public:
        BufferOperation(Loop &loop, int fd, bool fixed = false);

        // Destructor
        ~BufferOperation() override;

        // Is the operation waiting for a free buffer
        bool parked() const;

        void resume() override;

    protected:
        // Kernel is out of buffers, data waits in the socket until the user gives some back
        void wait_for_buffer();

        // Give back the buffer of a stopped operation
        void discard(int res, uint32_t flags) override;

    private:
        bool parked_;
    };
} // namespace kagune::detail
