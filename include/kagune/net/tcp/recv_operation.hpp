#pragma once

#include "kagune/core/buffer.hpp"
#include "kagune/core/buffer_operation.hpp"
#include "kagune/net/socket.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <system_error>

namespace kagune::net::tcp
{
    // Received bytes or the reason of the failure, an empty buffer means that the peer closed the connection
    using RecvResult = std::expected<kagune::Buffer, std::error_code>;
    using RecvCallback = std::function<void(RecvResult)>;

    namespace detail
    {
        // Submits recvs and decodes their CQEs, subclasses decide how the result is delivered
        class RecvOperation : public kagune::detail::BufferOperation
        {
        public:
            RecvOperation(kagune::Loop &loop, int fd, bool fixed, kagune::RecvMode mode);

        protected:
            // Called for every result, this object can be destroyed during the call if armed() is false
            virtual void deliver(RecvResult result) = 0;

            void prepare(io_uring_sqe *sqe) override;
            void finish(int res, uint32_t flags) override;

        private:
            kagune::RecvMode mode_;
        };
    } // namespace detail
} // namespace kagune::net::tcp
