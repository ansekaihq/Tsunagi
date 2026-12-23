# tsunagi-tests — part 3: test support library (`tests/support`)

## What this part is

Tsunagi is the io_uring network engine of the Ansekai backend (Ansekai is the game backend product; Tsunagi is its lowest layer, it moves bytes over sockets and files using the Linux io_uring kernel interface). Every test of Tsunagi is a small program of its own. These programs all need the same helpers: a way to register and run tests, a way to stop when a check fails, a few socket helpers, and a safe way to open a `Loop` (the Tsunagi object that owns one io_uring ring and runs all its callbacks).

This part is those helpers. It is a tiny static library called `tsunagi_test_support`, built from `support/test.cpp`, `support/net.cpp`, `support/loop.cpp` and `support/big_buffer.cpp`. There is no test framework like gtest. The "framework" is one macro to define a test, one macro to check a condition, and a `main` function that runs everything.

The support library also has one important job that is easy to miss: after every test it checks that the process did not leak file descriptors (FDs, the numbers the kernel gives for open files and sockets). So every test of the project gets a free FD leak check.

## How it works from start to finish

```
test file (e.g. core/loop_test.cpp)
  TSUNAGI_TEST(name) { ... }          -> a static Registration object
        |                                 runs before main() and pushes {name, function}
        v                                 into a function-local static vector
main() in support/test.cpp
  for each registered test (optionally filtered by argv[1] substring):
      before = open_fds()
      try { test.function() }
      catch (Skipped)  -> print "skip name: reason", go to next test
      TSUNAGI_CHECK(fds_are_back(before))   (waits up to ~100 ms for the kernel)
      print "ok   name"
```

A failing `TSUNAGI_CHECK` prints `file:line: check failed: expression` to stderr and calls `std::abort()`. So the first failure ends the whole binary. A binary that returns normally means every test passed or was skipped.

CMake (`tests/CMakeLists.txt`) makes one executable per test file with the function `tsunagi_add_test(name source)`. Each one links `tsunagi_test_support`, which links `tsunagi` and `Threads::Threads`. The `tests` directory is a PUBLIC include directory, so test files write `#include "support/test.hpp"`. Every test runs with `TIMEOUT 120` and `RUN_SERIAL TRUE`, because rings and zero copy sends share the user's `ulimit -l` (locked memory limit), and tests that run together would take it from each other.

Typical use in a test:

```cpp
#include "support/loop.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

TSUNAGI_TEST(echo_works)
{
    auto loop = tsunagi::test::open_loop(options);   // may skip the test
    auto [client, server] = tsunagi::test::socket_pair();
    tsunagi::test::write_all(client, "hi");
    TSUNAGI_CHECK(tsunagi::test::read_all(server, 2) == "hi");
    ::close(client); ::close(server);                // must close, or the FD check aborts
}
```

You run one test binary with a filter: `./loop_test some_name` runs only tests whose name contains `some_name` (it is a plain substring search with `strstr`).

## Files

### `tests/support/loop.hpp` — declares `open_loop`

A header with a single function. It includes `tsunagi/core/loop.hpp` (needs `LoopOptions` and `Loop`) and `<memory>` (for `unique_ptr`). The comment in the header explains why it exists: the kernel frees the locked memory of old rings a little later, so a new loop may fail to open for a short time. The test is skipped if `ulimit -l` stays full, because other programs of the user can be holding it.

#### `std::unique_ptr<tsunagi::Loop> tsunagi::test::open_loop(const tsunagi::LoopOptions &options)`

- What: creates a `Loop` with the given options and returns it owned by a `unique_ptr`.
- Why: a plain `Loop` constructor can throw `std::system_error` with `ENOMEM` when the locked memory budget is still used by rings that were just destroyed (the kernel gives that memory back with a delay). Tests run one after another, so this would make tests fail at random.
- Parameters: `options`, a `LoopOptions` passed straight to the `Loop` constructor.
- Returns: the loop. It never returns null. If it cannot open a loop it does not return at all, it skips the test.
- Side effects: creates an io_uring ring (kernel memory, FDs). Sleeps while waiting.
- Callers: 9 calls in the test files (the core, net and fs tests).
- Edge cases: see the definition in `loop.cpp` below.

### `tests/support/loop.cpp` — the retry loop behind `open_loop`

Defines the constants `kRetries` and `kRetryUs` and the function. Includes `unistd.h` for `usleep`, `cerrno` for `ENOMEM`, and `system_error`.

#### `constexpr int kRetries = 300`

How many times `open_loop` tries to create the loop.

#### `constexpr int kRetryUs = 10000`

Sleep between tries in microseconds (10 ms). So the longest wait is about 300 x 10 ms = 3 seconds.

#### `tsunagi::test::open_loop(...)` (definition)

Steps:
1. Repeat up to `kRetries` times: try `std::make_unique<tsunagi::Loop>(options)` and return it if it works.
2. If a `std::system_error` is thrown, `TSUNAGI_CHECK(error.code().value() == ENOMEM)`. Any other error code is a real bug, so the test binary aborts at once. Only `ENOMEM` is treated as "try again later".
3. Sleep 10 ms and try again.
4. After all tries, call `tsunagi::test::skip("ulimit -l stays full")`. `skip` is `[[noreturn]]` (it throws), so the function has no return after it and the compiler does not complain.

Things to know: errors that are not `std::system_error` (for example another exception type from the `Loop` constructor) are not caught and will end the program. The skip is not a failure: `main` prints `skip <name>: ulimit -l stays full` and goes on.

### `tests/support/big_buffer.hpp`, `big_buffer.cpp` — `BigBuffer`, a buffer longer than 4 GiB

Maps one 64 MB `memfd` 65 times behind each other, so 4.06 GiB of addresses need only 64 MB of memory. A byte written at one place shows up in every copy. `data()` is the start, `view()` all of it, `kSize` its length. Used by `fs_test.cpp` and `stream_test.cpp` to test lengths that don't fit in 32 bits. The destructor unmaps it and closes the memfd.

### `tests/support/net.hpp` — declares the socket helpers

Includes `cstddef`, `cstdint`, `string`, `string_view`. Contains one struct and nine functions in the namespace `tsunagi::test`. All the helpers use raw POSIX sockets on purpose: they talk to Tsunagi from the outside, so a bug in Tsunagi cannot hide in the test helper. They only use IPv4 loopback (127.0.0.1), except `connect_to_v6` which uses `::1`.

#### `struct SocketPair { int client; int server; }`

Two connected TCP sockets, as raw FDs. `client` is the side that connected, `server` is the side that was accepted. The caller owns both and must close them (the FD check in `main` aborts if they stay open).

#### `int open_fds()`

Declared here, defined in `net.cpp`. Counts the open FDs of this process. Used by `main` in `test.cpp` (the only caller in the repository).

#### `uint16_t port_of(int fd)`

Gets the local port a socket is bound to. Needed when a test binds to port 0 (the kernel picks a free port) and must learn which one it got. 49 calls in tests.

#### `int connect_to(uint16_t port)`

Opens a blocking TCP client to `127.0.0.1:port` and returns its FD. 22 calls.

#### `int connect_to_v6(uint16_t port)`

Same, over IPv6 loopback `::1`. 3 calls (tests of dual stack listeners).

#### `SocketPair socket_pair()`

Makes a TCP connection "without tsunagi": the test process listens, connects and accepts by itself. Used when a test wants to hand one end to Tsunagi (as a `Stream`/`Socket`) and keep the other end as the remote peer. 47 calls, the most used helper after `port_of`.

#### `void write_all(int fd, std::string_view data)`

Writes the whole string with blocking `write` calls. 25 calls.

#### `std::string read_all(int fd, std::size_t size)`

Reads until `size` bytes arrived or the connection ended. 14 calls.

#### `void send_packet(uint16_t port, std::string_view data, int fd = -1)`

Sends one UDP datagram to `127.0.0.1:port`. If `fd` is given, that socket is used (so the source port stays the same across packets). 11 calls (udp tests).

#### `std::string random_bytes(std::size_t size, unsigned seed = 1)`

Returns `size` pseudo random bytes. The same seed gives the same bytes, so a test can generate data on one side and generate it again to compare on the other side. 32 calls.

### `tests/support/net.cpp` — implementation of the socket helpers

Includes the system headers for sockets (`arpa/inet.h`, `fcntl.h`, `netinet/in.h`, `sys/socket.h`, `unistd.h`) and `<random>`. Also includes `support/test.hpp` for `TSUNAGI_CHECK`. Helper functions do not return error codes: they check with `TSUNAGI_CHECK`, so on any socket error the test binary aborts with a message. This keeps the tests short.

#### `constexpr int kMaxCheckedFd = 4096`

How far `open_fds` looks. FD numbers from 0 up to 4095 are checked. An FD at 4096 or more is invisible to the leak check.

#### `sockaddr_in local_address(uint16_t port)` (anonymous namespace, private)

Builds an IPv4 address for `127.0.0.1` (`INADDR_LOOPBACK`) with the given port, converting to network byte order with `htonl` and `htons`. Used by `connect_to`, `socket_pair` and `send_packet`. With port 0 it is used for binding to "any free port".

#### `int tsunagi::test::open_fds()`

Loops FD 0..4095 and counts the ones where `fcntl(fd, F_GETFD)` does not return -1 (meaning the FD is open). The expression `count += (... != -1)` adds 1 or 0. Cost: 4096 system calls, fine for a test. Edge case: the check counts everything open, including stdin/out/err and the FDs of any ring or thread that the process has, so it only means something as a before/after comparison.

#### `uint16_t tsunagi::test::port_of(int fd)`

Calls `getsockname` and returns the port in host byte order (`ntohs`). Aborts if `getsockname` fails. It reads `sockaddr_in`, so it is meant for IPv4 sockets (for an IPv6 socket the port field sits at the same offset in `sockaddr_in6`, but the code does not rely on that on purpose: (unclear: whether tests call it on IPv6 sockets)).

#### `int tsunagi::test::connect_to(uint16_t port)`

Creates a `SOCK_STREAM` socket, `connect`s to loopback and checks it is 0. Does not check that `socket` itself worked. Returns the connected FD, blocking mode. If nothing listens on the port, `connect` fails and the binary aborts.

#### `int tsunagi::test::connect_to_v6(uint16_t port)`

Same with `AF_INET6`, `in6addr_loopback` (`::1`). The address struct is built inside the function.

#### `tsunagi::test::SocketPair tsunagi::test::socket_pair()`

1. Makes a listener socket and binds it to loopback port 0.
2. `listen` with backlog 1.
3. `connect_to(port_of(listener))` makes the client. Because the listener already listens, the connect finishes even before `accept` is called (the kernel queues it).
4. `accept` gives the server FD (checked to be `>= 0`).
5. Closes the listener and returns `{client, server}`.

The listener FD does not leak. The listener has no `SO_REUSEADDR`, which does not matter because the port is random. Result sockets are blocking.

#### `void tsunagi::test::write_all(int fd, std::string_view data)`

Loops: `write`, `TSUNAGI_CHECK(written > 0)`, then `data.remove_prefix(written)`. So a partial write is handled, and an error or a 0 write aborts. A write to a closed peer would raise SIGPIPE (the code does not use `MSG_NOSIGNAL`), which kills the process too.

#### `std::string tsunagi::test::read_all(int fd, std::size_t size)`

Makes a string of `size` zero bytes, reads into it until full. If `read` returns 0 (the peer closed) or a negative number, it stops. Then `resize(received)` and returns what it got. So a shorter string than asked means "the connection ended early". Tests use that to check that a connection was closed. It blocks while no data comes, so a test that expects data that never arrives will hang until the CMake timeout (120 seconds).

#### `void tsunagi::test::send_packet(uint16_t port, std::string_view data, int fd)`

Uses `fd` if it is `>= 0`, otherwise makes a new UDP socket. `sendto` to loopback, then `TSUNAGI_CHECK` that the whole datagram was sent. Closes the socket only if it created it. Note: it never closes the socket the caller gave.

#### `std::string tsunagi::test::random_bytes(std::size_t size, unsigned seed)`

Uses `std::mt19937` seeded with `seed` and fills a string with `static_cast<char>(generator())` (the low 8 bits of each number). Same seed and same size give the same bytes, on every run. Use different seeds when two buffers must be different.

### `tests/support/test.hpp` — the tiny test framework header

Includes `cstdio` and `cstdlib` for the macros.

#### `TSUNAGI_CHECK(condition)` (macro)

Wrapped in `do { ... } while (false)` so it works like one statement. If the condition is false it prints `file:line: check failed: <condition text>` to stderr and calls `std::abort()`. It does not depend on `NDEBUG`, so it works in release builds too (unlike `assert`). It does not unwind: no destructors run and later tests do not run. Everything that is not a `TSUNAGI_CHECK` in a test (like a thrown exception that nobody catches) also ends the binary.

#### `TSUNAGI_TEST(name)` (macro)

Expands to three parts: a forward declaration `static void name();`, a static `tsunagi::test::Registration name##_registration(#name, name);` and the start of the definition `static void name()`. You write the body right after the macro in braces. The static object runs its constructor before `main`, which puts the test in the list. The test name is a string made from the identifier, so it must be a valid C++ name and unique in its file. Tests run in the order the objects are made, which is the order in the file (within one translation unit); the `main` is in the support library, and each test executable has one test source, so the order is the source order.

#### `using TestFunction = void (*)()`

The type of a test: a plain function with no arguments and no result.

#### `class Registration`

A class with one constructor `Registration(const char *name, TestFunction function)`. It has no members. The constructor only adds the test to the list. Defined in `test.cpp`. The name pointer is stored as is (not copied), which is fine because it comes from a string literal.

#### `[[noreturn]] void skip(const char *reason)`

Ends the running test as skipped. For machines that lack something the test needs (huge pages, enough locked memory). Callers: `open_loop` and two places in `core/buffer_test.cpp` (huge page pool empty, no huge pages in the kernel, pool bigger than the request).

### `tests/support/test.cpp` — registry, skip and `main`

Includes `support/test.hpp`, `support/net.hpp` (for `open_fds`), `unistd.h`, `cstring`, `iostream`, `vector`.

#### `constexpr int kFdRetries = 100`

Number of checks while waiting for FDs to be closed by the kernel.

#### `constexpr int kFdRetryUs = 1000`

Wait between checks, 1 ms. So the wait is at most about 100 ms. The comment says the kernel closes the files of a ring a little later (an io_uring ring is torn down by a kernel worker after the ring FD is closed).

#### `struct Test { const char *name; TestFunction function; }` (private)

One registered test.

#### `struct Skipped { const char *reason; }` (private)

The exception object thrown by `skip`. It is a plain struct, not derived from `std::exception`, so a test that writes `catch (const std::exception &)` will not swallow a skip. A `catch (...)` in a test would swallow it, so do not use that around code that may skip.

#### `std::vector<Test> &tests()` (private)

Returns a function-local static vector. Why a function: static objects in different files are made in no fixed order ("static initialization order fiasco"). A static inside a function is made the first time it is used, so the first `Registration` always finds a ready list.

#### `bool fds_are_back(int before)` (private)

Up to `kFdRetries` times: if `open_fds() == before` return true, otherwise `usleep(kFdRetryUs)`. Returns false if the count never came back. Not a "less or equal" check: a count that is lower than before (the test closed an FD that was open before it started) also fails. So a test must not close FDs it did not open.

#### `Registration::Registration(const char *name, TestFunction function)`

Does `tests().push_back({name, function})`. Runs at program start.

#### `void skip(const char *reason)`

`throw Skipped{reason}`. Caught in `main`.

#### `int main(int argc, char **argv)`

1. Loops over all registered tests.
2. If `argv[1]` exists and the test name does not contain it (`strstr`), the test is skipped silently (no output at all).
3. Takes `before = open_fds()`.
4. Runs the test inside `try`. If `Skipped` is caught, prints `skip <name>: <reason>` and does `continue`. Note that a skipped test does not get the FD check (it `continue`s before it), so a test that opened things and then skipped is not checked.
5. `TSUNAGI_CHECK(fds_are_back(before))` aborts if the process still has more (or fewer) FDs than before.
6. Prints `ok   <name>` (three spaces so it lines up with `skip`).
7. After the loop `main` returns 0 (implicit). So "exit code 0 with some `skip` lines" is a pass. If the filter matches nothing, it also exits 0 and prints nothing.

Only one `main` exists in the repo, here, so a test file must not define its own `main`.

## Settings, constants and limits

| Name | Value | Meaning |
|---|---|---|
| `kMaxCheckedFd` (`net.cpp`) | 4096 | `open_fds` looks at FD numbers 0..4095 only |
| `kFdRetries` (`test.cpp`) | 100 | tries of the FD check after a test |
| `kFdRetryUs` (`test.cpp`) | 1000 us | wait between FD checks (about 100 ms total) |
| `kRetries` (`loop.cpp`) | 300 | tries to open a loop |
| `kRetryUs` (`loop.cpp`) | 10000 us | wait between loop tries (about 3 s total) |
| `TIMEOUT` (CMake) | 120 s | limit per test executable |
| `RUN_SERIAL` (CMake) | TRUE | test executables never run at the same time |
| `random_bytes` default seed | 1 | same bytes on every run |
| `send_packet` default `fd` | -1 | means "make a temporary socket" |
| Compile options | `-Wall -Wextra` | for every test executable (not for the support library) |

## Things that bite

- A test must close every FD it opens (`socket_pair`, `connect_to`, `connect_to_v6` give you raw FDs). Otherwise `main` aborts after the test with `check failed: fds_are_back(before)`, and the message names `test.cpp`, not your test (the line of the check is inside `main`; the last `ok` line printed shows which test came before).
- The FD check compares counts, not numbers. Closing an FD that was open before the test also breaks it.
- FDs at 4096 or above are not counted.
- `TSUNAGI_CHECK` aborts the whole binary. The tests after the failing one never run.
- `skip` is an exception. Do not call it inside code that has `catch (...)`, and do not call it from another thread (an exception from a thread without a handler ends the program).
- A skipped test is not checked for FD leaks.
- `read_all` blocks. If the data never comes and the peer stays open, the test hangs until the 120 s CMake timeout.
- `write_all` to a peer that already closed gets SIGPIPE and kills the process.
- Tests that need locked memory (rings, zero copy sends) must run serially. Do not remove `RUN_SERIAL`.
- `open_loop` treats only `ENOMEM` as "wait". Another error code aborts. That is on purpose, so real problems are not hidden by a skip.
- Registration order: use the function-local static in `tests()`. A global vector would break because registrations run before `main`.
- The filter is a substring match and silent; a typo in the filter runs nothing and still exits 0.

## How to change it

1. **Add a new test file.** Create e.g. `tests/net/foo_test.cpp`, include `support/test.hpp`, write tests with `TSUNAGI_TEST(name) { ... }` and checks with `TSUNAGI_CHECK`. Do not write `main`. Then add one line to `tests/CMakeLists.txt`: `tsunagi_add_test(foo_test net/foo_test.cpp)`.
2. **Add a new socket helper.** Declare it in `support/net.hpp` (namespace `tsunagi::test`, with a short comment), define it in `support/net.cpp` as `tsunagi::test::name(...)` using `TSUNAGI_CHECK` for errors, and put private helpers in the anonymous namespace like `local_address`. No CMake change is needed because `net.cpp` is already in the library.
3. **Add a new support source file.** Create `support/x.hpp` and `support/x.cpp`, then add `support/x.cpp` to the `add_library(tsunagi_test_support STATIC ...)` list in `tests/CMakeLists.txt`.
4. **Make a test skip on a machine without a feature.** Check the feature at the top of the test and call `tsunagi::test::skip("reason")`. Do it before opening FDs, since a skipped test skips the FD check but still may leak.
5. **Wait longer for the kernel.** Change `kFdRetries` / `kFdRetryUs` in `test.cpp` (FD check) or `kRetries` / `kRetryUs` in `loop.cpp` (loop open).
