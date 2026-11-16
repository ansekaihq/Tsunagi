#pragma once

#include "tsunagi/core/operation.hpp"
#include "tsunagi/core/timer.hpp"
#include "tsunagi/net/socket.hpp"
#include "tsunagi/net/tcp/stream.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <system_error>

namespace tsunagi::net::tcp
{
    // Accepted stream or the reason of the failure
    using AcceptResult = std::expected<Stream, std::error_code>;
    using AcceptCallback = std::function<void(AcceptResult)>;

    namespace detail
    {
        // Submits accepts and decodes their CQEs, subclasses decide how the result is delivered
        class AcceptOperation : public tsunagi::detail::Operation
        {
        public:
            AcceptOperation(tsunagi::Loop &loop, int fd, tsunagi::AcceptMode mode);

            // A multi shot accept waits and tries again when the process is out of FDs or memory
            bool active() const override;

        protected:
            // Called for every result, this object can be destroyed during the call if armed() is false
            virtual void deliver(AcceptResult result) = 0;

            void prepare(io_uring_sqe *sqe) override;
            void finish(int res, uint32_t flags) override;
            void discard(int res, uint32_t flags) override;

        private:
            tsunagi::AcceptMode mode_;
            bool direct_; // Accept into the table of the ring
            bool retrying_;
            tsunagi::Timer retry_;
        };
    } // namespace detail
} // namespace tsunagi::net::tcp
