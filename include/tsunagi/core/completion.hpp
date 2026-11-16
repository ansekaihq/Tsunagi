#pragma once

#include <cstdint>

namespace tsunagi::detail
{
    // Base of everything that waits for a CQE, its address is the user_data of the SQE
    class Completion
    {
    public:
        virtual ~Completion() = default;

        // Called for every CQE, multi shot operations are called more than once
        virtual void complete(int res, uint32_t flags) = 0;
    };
} // namespace tsunagi::detail
