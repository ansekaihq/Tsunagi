#pragma once

#include "tsunagi/core/buffer.hpp"
#include "tsunagi/core/buffer_operation.hpp"
#include "tsunagi/core/timer.hpp"
#include "tsunagi/net/address.hpp"
#include "tsunagi/net/socket.hpp"

#include <netinet/in.h>
#include <sys/socket.h>

#include <cstdint>
#include <expected>
#include <functional>
#include <system_error>

namespace tsunagi::net::udp
{
    // A received packet
    struct Datagram
    {
        tsunagi::Buffer data;
        tsunagi::net::Address from;
        bool truncated; // Packet was bigger than a buffer, the rest is lost
    };

    // Received packet or the reason of the failure
    using RecvResult = std::expected<Datagram, std::error_code>;
    using RecvCallback = std::function<void(RecvResult)>;

    namespace detail
    {
        // Submits recvmsgs and decodes their CQEs, subclasses decide how the result is delivered
        class RecvOperation : public tsunagi::detail::BufferOperation
        {
        public:
            RecvOperation(tsunagi::Loop &loop, int fd, tsunagi::RecvMode mode);

            // A multi shot recv waits a moment and goes on after an error
            bool active() const override;

        protected:
            // Called for every result, this object can be destroyed during the call if armed() is false
            virtual void deliver(RecvResult result) = 0;

            void prepare(io_uring_sqe *sqe) override;
            void finish(int res, uint32_t flags) override;

        private:
            // Decode the layout of a CQE
            Datagram decode_multishot(int res, uint16_t id, uint32_t flags);
            Datagram decode_single(int res, uint16_t id, uint32_t flags);

            tsunagi::RecvMode mode_;
            msghdr msg_; // Kernel reads it, and fills it on single shot
            sockaddr_in6 from_; // Big enough for both families
            bool retrying_;
            tsunagi::Timer retry_;
        };
    } // namespace detail
} // namespace tsunagi::net::udp
