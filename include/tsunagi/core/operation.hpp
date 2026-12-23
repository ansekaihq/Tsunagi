#pragma once

#include "tsunagi/core/loop.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace tsunagi::detail
{
    // Linux moves no more than this in one read, write or send, and an SQE has only 32 bits for a length
    // An operation with more bytes than that goes on with the rest in its next SQE
    inline constexpr std::size_t kMaxStep = 0x7ffff000;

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

        // Will the operation deliver more results, it can be waiting for something outside of the kernel
        virtual bool active() const;

        void complete(int res, uint32_t flags) override;

    protected:
        // Fill the SQE
        virtual void prepare(io_uring_sqe *sqe) = 0;

        // Decode a CQE, this object can be destroyed during the call if armed() is false
        virtual void finish(int res, uint32_t flags) = 0;

        // Free what a CQE of a stopped operation carries
        virtual void discard(int res, uint32_t flags) = 0;

        // Does the next SQE work on the direct descriptor, it can target something else for a step
        virtual bool uses_fixed_file() const;

        Loop &loop() const;
        int fd() const;

    private:
        Loop *loop_;
        int fd_;
        bool fixed_; // FD is a direct descriptor
        bool armed_;
        bool cancelled_;
    };
} // namespace tsunagi::detail
