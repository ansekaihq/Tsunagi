#include "kagune/net/udp/recv_operation.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <utility>

/**
 * Usings
 */
using Datagram = kagune::net::udp::Datagram;
using RecvOperation = kagune::net::udp::detail::RecvOperation;

RecvOperation::RecvOperation(kagune::Loop &loop, int fd, kagune::RecvMode mode)
    : BufferOperation(loop, fd), mode_(mode), msg_{}, from_{}
{
    msg_.msg_namelen = sizeof(from_);

    // Multi shot writes the address to the buffer, it only needs the size
    if (mode_ == kagune::RecvMode::Single)
    {
        msg_.msg_name = &from_;
    }
}

/**
 * Fill the SQE
 */
void RecvOperation::prepare(io_uring_sqe *sqe)
{
    if (mode_ == kagune::RecvMode::Multishot)
    {
        io_uring_prep_recvmsg_multishot(sqe, fd(), &msg_, 0);
    }
    else
    {
        io_uring_prep_recvmsg(sqe, fd(), &msg_, 0);
    }

    sqe->flags |= IOSQE_BUFFER_SELECT;
    sqe->buf_group = loop().buffers().group();
}

/**
 * Decode the CQE
 */
void RecvOperation::finish(int res, uint32_t flags)
{
    if (res == -ENOBUFS)
    {
        wait_for_buffer();
        return;
    }

    if (res < 0)
    {
        deliver(std::unexpected(std::error_code(-res, std::system_category())));
        return;
    }

    auto id = static_cast<uint16_t>(flags >> IORING_CQE_BUFFER_SHIFT);
    Datagram datagram = mode_ == kagune::RecvMode::Multishot ? decode_multishot(res, id, flags) : decode_single(res, id, flags);

    // Kernel can end a multi shot recv at any time
    if (!armed() && mode_ == kagune::RecvMode::Multishot)
    {
        arm();
    }

    deliver(std::move(datagram));
}

/**
 * Multi shot puts a header and the address before the payload
 */
Datagram RecvOperation::decode_multishot(int res, uint16_t id, uint32_t flags)
{
    auto &buffers = loop().buffers();
    char *memory = buffers.cursor(id);

    io_uring_recvmsg_out *out = io_uring_recvmsg_validate(memory, res, &msg_);
    auto *payload = static_cast<char *>(io_uring_recvmsg_payload(out, &msg_));

    sockaddr_in6 from{};
    std::memcpy(&from, io_uring_recvmsg_name(out), std::min<std::size_t>(out->namelen, sizeof(from)));

    return {buffers.take(id, res, flags, payload - memory, io_uring_recvmsg_payload_length(out, res, &msg_)),
            kagune::net::Address(reinterpret_cast<const sockaddr *>(&from), sizeof(from)),
            (out->flags & MSG_TRUNC) != 0};
}

/**
 * Single shot puts only the payload to the buffer and the rest to the msghdr
 */
Datagram RecvOperation::decode_single(int res, uint16_t id, uint32_t flags)
{
    return {loop().buffers().take(id, res, flags),
            kagune::net::Address(reinterpret_cast<const sockaddr *>(&from_), sizeof(from_)),
            (msg_.msg_flags & MSG_TRUNC) != 0};
}
