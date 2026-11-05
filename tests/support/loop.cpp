#include "support/loop.hpp"

#include "support/test.hpp"

#include <unistd.h>

#include <cerrno>
#include <system_error>

/**
 * Constants
 */
constexpr int kRetries = 300;
constexpr int kRetryUs = 10000;

std::unique_ptr<kagune::Loop> kagune::test::open_loop(const kagune::LoopOptions &options)
{
    for (int retry = 0; retry < kRetries; retry++)
    {
        try
        {
            return std::make_unique<kagune::Loop>(options);
        }
        catch (const std::system_error &error)
        {
            KAGUNE_CHECK(error.code().value() == ENOMEM);
            ::usleep(kRetryUs);
        }
    }

    kagune::test::skip("ulimit -l stays full");
}
