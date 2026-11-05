#pragma once

#include "kagune/core/loop.hpp"

#include <memory>

namespace kagune::test
{
    // Kernel frees the locked memory of old rings a little later, so a new loop can wait for it
    // The test is skipped if ulimit -l stays full, other programs of the user can be holding it
    std::unique_ptr<kagune::Loop> open_loop(const kagune::LoopOptions &options);
} // namespace kagune::test
