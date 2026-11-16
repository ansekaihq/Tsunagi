#include "support/test.hpp"

#include "support/net.hpp"

#include <unistd.h>

#include <cstring>
#include <iostream>
#include <vector>

/**
 * Constants
 */
constexpr int kFdRetries = 100; // Kernel closes files of a ring a little later
constexpr int kFdRetryUs = 1000;

namespace
{
    struct Test
    {
        const char *name;
        tsunagi::test::TestFunction function;
    };

    struct Skipped
    {
        const char *reason;
    };

    // Lives in a function, so it is ready before the first registration
    std::vector<Test> &tests()
    {
        static std::vector<Test> list;
        return list;
    }

    // Wait for the kernel, then the count must be the same as before the test
    bool fds_are_back(int before)
    {
        for (int retry = 0; retry < kFdRetries; retry++)
        {
            if (tsunagi::test::open_fds() == before)
            {
                return true;
            }

            ::usleep(kFdRetryUs);
        }

        return false;
    }
} // namespace

tsunagi::test::Registration::Registration(const char *name, TestFunction function)
{
    tests().push_back({name, function});
}

void tsunagi::test::skip(const char *reason)
{
    throw Skipped{reason};
}

// Runs every test, or the ones that have the first argument in their name
int main(int argc, char **argv)
{
    for (const Test &test : tests())
    {
        if (argc > 1 && std::strstr(test.name, argv[1]) == nullptr)
        {
            continue;
        }

        int before = tsunagi::test::open_fds();

        try
        {
            test.function();
        }
        catch (const Skipped &skipped)
        {
            std::cout << "skip " << test.name << ": " << skipped.reason << std::endl;
            continue;
        }

        TSUNAGI_CHECK(fds_are_back(before));

        std::cout << "ok   " << test.name << std::endl;
    }
}
