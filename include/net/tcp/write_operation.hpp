#pragma once

#include "core/buffer.hpp"
#include "core/operation.hpp"
#include "net/socket.hpp"

#include <sys/socket.h>
#include <sys/uio.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <string_view>
#include <system_error>

namespace kagune::net::tcp
{
    // Count of written bytes or the reason of the failure
    using WriteResult = std::expected<std::size_t, std::error_code>;
    using WriteCallback = std::function<void(WriteResult)>;

    // Most writes that one sendmsg can carry
    inline constexpr unsigned kMaxCoalesced = 64;

    namespace detail
    {
        // Sends queued writes in order, one SQE at a time
        class WriteOperation : public kagune::detail::Operation
        {
        public:
            WriteOperation(kagune::Loop &loop, int fd, bool fixed);

            // Add to the queue, owner keeps data alive when it comes from a received buffer
            void write(std::string_view data, kagune::Buffer owner, WriteCallback callback, kagune::WriteMode mode);

        protected:
            void prepare(io_uring_sqe *sqe) override;
            void finish(int res, uint32_t flags) override;
            void discard(int res, uint32_t flags) override;

        private:
            struct PendingWrite
            {
                std::string_view data;
                kagune::Buffer owner;
                kagune::WriteMode mode;
                std::size_t offset;
                WriteCallback callback;
            };

            // Fill the SQE with the coalesced writes at the front of the queue
            void prepare_coalesced(io_uring_sqe *sqe);

            // Handle the result of a send
            void advance(int res);

            // Fail everything in the queue, this object can be destroyed during the call
            void fail(int error);

            std::deque<PendingWrite> writes_;
            int sent_; // Result of a zero copy send, it waits for the notification
            unsigned in_flight_; // Writes that are in the current SQE
            msghdr msg_;
            iovec iovecs_[kMaxCoalesced];
        };
    } // namespace detail
} // namespace kagune::net::tcp
