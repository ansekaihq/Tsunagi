#pragma once

#include "kagune/core/buffer.hpp"
#include "kagune/core/operation.hpp"
#include "kagune/core/write_budget.hpp"
#include "kagune/core/write_pool.hpp"
#include "kagune/net/socket.hpp"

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

            // Destructor
            ~WriteOperation() override;

            // Add to the queue, owner keeps data alive when it comes from a received buffer
            void write(std::string_view data, kagune::Buffer owner, WriteCallback callback, kagune::WriteMode mode);

            // Add a buffer of the write pool to the queue
            void write(kagune::WriteBuffer buffer, WriteCallback callback, kagune::WriteMode mode);

            // Add a part of a file to the queue, owned means that the FD is closed at the end
            void send_file(int file_fd, bool owned, std::size_t offset, std::size_t size, WriteCallback callback);

            // Add the end of the writes to the queue, the peer sees it after everything before it is sent
            void shutdown(WriteCallback callback);

            // Get the counter of queued bytes
            kagune::detail::WriteBudget &budget();

        protected:
            void prepare(io_uring_sqe *sqe) override;
            void finish(int res, uint32_t flags) override;
            void discard(int res, uint32_t flags) override;
            bool uses_fixed_file() const override;

        private:
            enum class Kind
            {
                Data,
                File,
                Shutdown
            };

            struct PendingWrite
            {
                Kind kind;
                std::string_view data;
                kagune::Buffer owner;
                kagune::WriteMode mode;
                std::size_t offset; // Bytes that are done
                WriteCallback callback;
                kagune::WriteBuffer write_owner = {};
                int file_fd = -1;
                bool file_owned = false;
                std::size_t file_start = 0;
                std::size_t file_size = 0;
            };

            // Add to the queue and start if nothing else is running
            void enqueue(PendingWrite pending, std::size_t bytes);

            // Fill the SQE with the step of a file, bytes go to a pipe and from the pipe to the socket
            void prepare_file(io_uring_sqe *sqe, const PendingWrite &pending);

            // Handle the result of a step of a file
            void advance_file(int res);

            // Close the file of a finished write
            void close_file(PendingWrite &pending);

            // Fill the SQE with the coalesced writes at the front of the queue
            void prepare_coalesced(io_uring_sqe *sqe);

            // Handle the result of a send
            void advance(int res);

            // Fail everything in the queue, this object can be destroyed during the call
            void fail(int error);

            std::deque<PendingWrite> writes_;
            int sent_; // Result of a zero copy send, it waits for the notification
            unsigned in_flight_; // Writes that are in the current SQE
            kagune::detail::WriteBudget budget_;
            int pipe_[2]; // Created for the first file
            std::size_t piped_; // Bytes of a file that wait in the pipe
            msghdr msg_;
            iovec iovecs_[kMaxCoalesced];
        };
    } // namespace detail
} // namespace kagune::net::tcp
