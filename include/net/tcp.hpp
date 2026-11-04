#pragma once

#include "core/loop.hpp"
#include "net/socket.hpp"

#include <expected>
#include <functional>
#include <memory>
#include <system_error>

namespace kagune::net
{
    namespace tcp
    {
        class Stream : public kagune::net::Socket
        {
        public:
            // Take ownership of a connected FD
            Stream(kagune::Loop &loop, int fd);

            kagune::Protocol proto() override;

            // Get the loop of this stream
            kagune::Loop *loop() const;

        private:
            kagune::Loop *loop_;
        };

        // Accepted stream or the reason of the failure
        using AcceptResult = std::expected<Stream, std::error_code>;
        using AcceptCallback = std::function<void(AcceptResult)>;

        namespace detail
        {
            // Submits accepts and decodes their CQEs, subclasses decide how the result is delivered
            class AcceptOperation : public kagune::detail::Completion
            {
            public:
                AcceptOperation(kagune::Loop &loop, int fd, kagune::AcceptMode mode);

                // Submit the accept
                void arm();

                // Is there an accept in the kernel
                bool armed() const;

                // Stop the accept, connections that arrive after this are closed
                void cancel();

                void complete(int res, uint32_t flags) override;

            protected:
                // Called for every result, this object can be destroyed during the call if armed() is false
                virtual void deliver(AcceptResult result) = 0;

            private:
                kagune::Loop *loop_;
                int fd_;
                kagune::AcceptMode mode_;
                bool armed_;
                bool cancelled_;
            };
        } // namespace detail

        class Listener : public kagune::net::Socket
        {
        public:
            // Listen an port, throws std::system_error on failure
            static Listener listen(kagune::Loop &loop, uint16_t port, kagune::AcceptMode mode = kagune::AcceptMode::Multishot); // Multi shot as default

            // Destructor, stops the accept
            ~Listener() override;

            // Move
            Listener(Listener &&other) noexcept = default;
            Listener &operator=(Listener &&other) noexcept = default;

            // Call the callback for accepted connections, throws std::system_error if the listener is closed or already accepting
            // Multishot keeps calling it until an error, Single calls it once
            void on_accept(AcceptCallback callback);

            // Stop the accept and close the FD
            void close() override;

            kagune::Protocol proto() override;

            // Get accept mode of this listener
            kagune::AcceptMode mode() const;

        private:
            Listener() = default;

            kagune::Loop *loop_ = nullptr;
            kagune::AcceptMode mode_ = kagune::AcceptMode::Multishot;
            std::unique_ptr<detail::AcceptOperation> operation_;
        };
    } // namespace tcp
} // namespace kagune::net
