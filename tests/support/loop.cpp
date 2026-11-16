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

std::unique_ptr<tsunagi::Loop> tsunagi::test::open_loop(const tsunagi::LoopOptions &options)
{
    for (int retry = 0; retry < kRetries; retry++)
    {
        try
        {
            return std::make_unique<tsunagi::Loop>(options);
        }
        catch (const std::system_error &error)
        {
            TSUNAGI_CHECK(error.code().value() == ENOMEM);
            ::usleep(kRetryUs);
        }
    }

    tsunagi::test::skip("ulimit -l stays full");
}
