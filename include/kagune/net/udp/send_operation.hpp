#pragma once

#include "kagune/core/buffer.hpp"
#include "kagune/core/operation.hpp"
#include "kagune/core/write_budget.hpp"
#include "kagune/core/write_pool.hpp"
#include "kagune/net/address.hpp"
#include "kagune/net/socket.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <string_view>
#include <system_error>

namespace kagune::net::udp
{
    // Count of sent bytes or the reason of the failure
    using SendResult = std::expected<std::size_t, std::error_code>;
    using SendCallback = std::function<void(SendResult)>;

    namespace detail
    {
        // Sends queued packets in order, one SQE at a time
        class SendOperation : public kagune::detail::Operation
        {
        public:
            SendOperation(kagune::Loop &loop, int fd);

            // Add to the queue, owner keeps data alive when it comes from a received buffer
            void send(std::string_view data, kagune::Buffer owner, const kagune::net::Address &to, SendCallback callback, kagune::WriteMode mode);

            // Add a buffer of the write pool to the queue
            void send(kagune::WriteBuffer buffer, const kagune::net::Address &to, SendCallback callback, kagune::WriteMode mode);

            // Get the counter of queued bytes
            kagune::detail::WriteBudget &budget();

        protected:
            void prepare(io_uring_sqe *sqe) override;
            void finish(int res, uint32_t flags) override;
            void discard(int res, uint32_t flags) override;

        private:
            struct PendingSend
            {
                std::string_view data;
                kagune::Buffer owner;
                kagune::net::Address to;
                kagune::WriteMode mode;
                SendCallback callback;
                kagune::WriteBuffer write_owner = {};
            };

            // Handle the result of a send
            void advance(int res);

            std::deque<PendingSend> sends_;
            int sent_; // Result of a zero copy send, it waits for the notification
            kagune::detail::WriteBudget budget_;
        };
    } // namespace detail
} // namespace kagune::net::udp
