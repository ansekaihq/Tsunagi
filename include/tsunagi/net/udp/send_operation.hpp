#pragma once

#include "tsunagi/core/buffer.hpp"
#include "tsunagi/core/operation.hpp"
#include "tsunagi/core/write_budget.hpp"
#include "tsunagi/core/write_pool.hpp"
#include "tsunagi/net/address.hpp"
#include "tsunagi/net/socket.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <string_view>
#include <system_error>

namespace tsunagi::net::udp
{
    // Count of sent bytes or the reason of the failure
    using SendResult = std::expected<std::size_t, std::error_code>;
    using SendCallback = std::function<void(SendResult)>;

    namespace detail
    {
        // Sends queued packets in order, one SQE at a time
        class SendOperation : public tsunagi::detail::Operation
        {
        public:
            SendOperation(tsunagi::Loop &loop, int fd);

            // Add to the queue, owner keeps data alive when it comes from a received buffer
            void send(std::string_view data, tsunagi::Buffer owner, const tsunagi::net::Address &to, SendCallback callback, tsunagi::WriteMode mode);

            // Add a buffer of the write pool to the queue
            void send(tsunagi::WriteBuffer buffer, const tsunagi::net::Address &to, SendCallback callback, tsunagi::WriteMode mode);

            // Get the counter of queued bytes
            tsunagi::detail::WriteBudget &budget();

        protected:
            void prepare(io_uring_sqe *sqe) override;
            void finish(int res, uint32_t flags) override;
            void discard(int res, uint32_t flags) override;

        private:
            struct PendingSend
            {
                std::string_view data;
                tsunagi::Buffer owner;
                tsunagi::net::Address to;
                tsunagi::WriteMode mode;
                SendCallback callback;
                tsunagi::WriteBuffer write_owner = {};
            };

            // Handle the result of a send
            void advance(int res);

            std::deque<PendingSend> sends_;
            int sent_; // Result of a zero copy send, it waits for the notification
            tsunagi::detail::WriteBudget budget_;
        };
    } // namespace detail
} // namespace tsunagi::net::udp
