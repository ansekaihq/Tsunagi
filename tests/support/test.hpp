#pragma once

#include <cstdio>
#include <cstdlib>

// Stop the test binary if the condition is false, it also works in release builds
#define TSUNAGI_CHECK(condition)                                                                 \
    do                                                                                          \
    {                                                                                           \
        if (!(condition))                                                                       \
        {                                                                                       \
            std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); \
            std::abort();                                                                       \
        }                                                                                       \
    } while (false)

// Define a test, it runs from main of support/test.cpp
#define TSUNAGI_TEST(name)                                                       \
    static void name();                                                         \
    static tsunagi::test::Registration name##_registration(#name, name);         \
    static void name()

namespace tsunagi::test
{
    using TestFunction = void (*)();

    // Adds a test to the list before main starts
    class Registration
    {
    public:
        Registration(const char *name, TestFunction function);
    };

    // Skip the running test, for machines that don't have what it needs
    [[noreturn]] void skip(const char *reason);
} // namespace tsunagi::test
