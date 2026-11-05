#pragma once

#include "kagune/core/buffer.hpp"
#include "kagune/core/buffer_operation.hpp"
#include "kagune/net/address.hpp"
#include "kagune/net/socket.hpp"

#include <netinet/in.h>
#include <sys/socket.h>

#include <cstdint>
#include <expected>
#include <functional>
#include <system_error>

namespace kagune::net::udp
{
    // A received packet
    struct Datagram
    {
        kagune::Buffer data;
        kagune::net::Address from;
        bool truncated; // Packet was bigger than a buffer, the rest is lost
    };

    // Received packet or the reason of the failure
    using RecvResult = std::expected<Datagram, std::error_code>;
    using RecvCallback = std::function<void(RecvResult)>;

    namespace detail
    {
        // Submits recvmsgs and decodes their CQEs, subclasses decide how the result is delivered
        class RecvOperation : public kagune::detail::BufferOperation
        {
        public:
            RecvOperation(kagune::Loop &loop, int fd, kagune::RecvMode mode);

        protected:
            // Called for every result, this object can be destroyed during the call if armed() is false
            virtual void deliver(RecvResult result) = 0;

            void prepare(io_uring_sqe *sqe) override;
            void finish(int res, uint32_t flags) override;

        private:
            // Decode the layout of a CQE
            Datagram decode_multishot(int res, uint16_t id, uint32_t flags);
            Datagram decode_single(int res, uint16_t id, uint32_t flags);

            kagune::RecvMode mode_;
            msghdr msg_; // Kernel reads it, and fills it on single shot
            sockaddr_in6 from_; // Big enough for both families
        };
    } // namespace detail
} // namespace kagune::net::udp
