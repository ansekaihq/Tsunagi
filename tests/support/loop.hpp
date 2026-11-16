#pragma once

#include "tsunagi/core/loop.hpp"

#include <memory>

namespace tsunagi::test
{
    // Kernel frees the locked memory of old rings a little later, so a new loop can wait for it
    // The test is skipped if ulimit -l stays full, other programs of the user can be holding it
    std::unique_ptr<tsunagi::Loop> open_loop(const tsunagi::LoopOptions &options);
} // namespace tsunagi::test
