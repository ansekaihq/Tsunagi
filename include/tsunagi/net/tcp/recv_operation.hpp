#pragma once

#include "tsunagi/core/buffer.hpp"
#include "tsunagi/core/buffer_operation.hpp"
#include "tsunagi/net/socket.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <system_error>

namespace tsunagi::net::tcp
{
    // Received bytes or the reason of the failure, an empty buffer means that the peer closed the connection
    using RecvResult = std::expected<tsunagi::Buffer, std::error_code>;
    using RecvCallback = std::function<void(RecvResult)>;

    namespace detail
    {
        // Submits recvs and decodes their CQEs, subclasses decide how the result is delivered
        class RecvOperation : public tsunagi::detail::BufferOperation
        {
        public:
            RecvOperation(tsunagi::Loop &loop, int fd, bool fixed, tsunagi::RecvMode mode);

            // Stop taking bytes out of the socket, they wait in the kernel and the window of TCP slows the peer down
            // A result that is already on its way still arrives
            void pause();

            // Take bytes again, where a pause stopped a recv that was running
            void unpause();

            bool paused() const;

            // A paused recv delivers again after unpause
            bool active() const override;

        protected:
            // Called for every result, this object can be destroyed during the call if armed() is false
            virtual void deliver(RecvResult result) = 0;

            void prepare(io_uring_sqe *sqe) override;
            void finish(int res, uint32_t flags) override;

        private:
            tsunagi::RecvMode mode_;
            bool paused_;
            bool cancelling_; // The recv in the kernel was asked to stop, its last CQE is still to come
            bool receiving_;  // It was receiving when it paused, unpause starts it again
        };
    } // namespace detail
} // namespace tsunagi::net::tcp
