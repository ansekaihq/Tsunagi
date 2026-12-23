# tsunagi-tests: module index

## What this module is

Tsunagi is the network engine of the Ansekai project. Ansekai is the game backend platform. Tsunagi is only the engine under it: it is built on Linux `io_uring` (a kernel feature where you put I/O jobs in a ring, a shared queue, and the kernel finishes them in the background). Tsunagi gives loops, TCP and UDP sockets, timers and async files. HTTP, rooms, plugins and game logic are not in Tsunagi; they live in Ansekai.

This module is two things:

1. The tests of Tsunagi, in `Tsunagi/tests`. There is no test framework like GoogleTest. The project has a tiny own one (`tests/support/test.hpp` and `test.cpp`).
2. Four small example programs in `Tsunagi/examples`. They show how to use the public API.

## Where it sits in the system

```
ctest / a developer
   |  runs
   v
test executables (11)  ---links--->  tsunagi_test_support (tests/support)
   |                                      |
   +--------- both link ---------->  tsunagi (the engine, include/ and src/)
                                          |
                                          v
                                   Linux kernel (io_uring)
```

- Who calls it: `ctest`, or a person running `./loop_test` by hand. Nothing in Ansekai calls these tests.
- What it calls: the public API of Tsunagi (`Loop`, `Timer`, `Stream`, `Listener`, `UdpSocket`, `File`, write pool) and plain Linux system calls for the test side.
- It is built only when Tsunagi is the top CMake project (`PROJECT_IS_TOP_LEVEL` in `Tsunagi/CMakeLists.txt`). As a subproject (inside Ansekai) neither tests nor examples are built.

## Files and where they are explained

| File | What it holds | Where |
|---|---|---|
| `examples/hello_http/*` | smallest HTTP server, one loop | [part 1](part-1.md#files) |
| `examples/multithread_http/*` | HTTP server, one loop per thread | [part 1](part-1.md#files) |
| `examples/udp_echo/*` | UDP echo server | [part 1](part-1.md#files) |
| `examples/udp_sockperf/*` | answers sockperf, prints packets per second | [part 1](part-1.md#files) |
| `tests/CMakeLists.txt` | support library, `tsunagi_add_test`, 11 registrations | [part 1](part-1.md#files) |
| `tests/core/buffer_test.cpp` | receive buffer ring, huge pages | [part 1](part-1.md#files) |
| `tests/core/loop_test.cpp` | the event loop, ticks, post, stop | [part 1](part-1.md#files) |
| `tests/core/timer_test.cpp` | `after`, `every`, skip and catch-up modes | [part 1](part-1.md#files) |
| `tests/core/write_pool_test.cpp` | the write buffer pool | [part 1](part-1.md#files) |
| `tests/fs/fs_test.cpp` | async files | [part 1](part-1.md#files) |
| `tests/net/file_test.cpp` | sending a file over a TCP stream | [part 1](part-1.md#files) |
| `tests/net/listener_test.cpp` | TCP `Listener` | [part 2](part-2.md#files) |
| `tests/net/modes_test.cpp` | all engine option combinations | [part 2](part-2.md#files) |
| `tests/net/socket_test.cpp` | `Address`, moves, ports, bind addresses | [part 2](part-2.md#files) |
| `tests/net/stream_test.cpp` | TCP `Stream` | [part 2](part-2.md#files) |
| `tests/net/udp_test.cpp` | `UdpSocket` | [part 2](part-2.md#files) |
| `tests/support/loop.hpp`, `loop.cpp` | `open_loop` with retry | [part 3](part-3.md#files), [part 2](part-2.md#files) |
| `tests/support/net.hpp`, `net.cpp` | plain socket helpers | [part 3](part-3.md#files) |
| `tests/support/big_buffer.hpp`, `big_buffer.cpp` | a buffer longer than 4 GiB over 64 MB of memory | [part 3](part-3.md#files) |
| `tests/support/test.hpp`, `test.cpp` | macros, registry, `main`, FD leak check | [part 3](part-3.md#files) |

Each part also has the sections [How it works](part-1.md#how-it-works-from-start-to-finish), "Settings, constants and limits", "Things that bite" and "How to change it" (same headings in parts 2 and 3).

The engine itself is described in the guide of module `tsunagi-core`: [part 1](../tsunagi-core/part-1.md), [part 2](../tsunagi-core/part-2.md).

## Key concepts

- **Test registration.** `TSUNAGI_TEST(name) { ... }` makes a static function and a static `Registration` object. The object is built before `main` and puts the name and function in a list. `main` (in `support/test.cpp`) runs them in source order.
- **`TSUNAGI_CHECK(cond)`.** If false: print file, line and text, then `std::abort()`. Works in release builds. The first failure kills the whole executable.
- **FD leak check.** After each test, `main` waits (about 100 ms) until the number of open file descriptors is the same as before. A leak aborts.
- **Skip.** `tsunagi::test::skip(reason)` throws a private exception. `main` prints `skip <name>: <reason>` and goes on.
- **One executable per file, run serially.** `RUN_SERIAL` and `TIMEOUT 120` in CMake, because rings and zero copy sends share the user's locked memory (`ulimit -l`).
- **Plain test side.** Tests use plain blocking sockets for the "other" side, so a Tsunagi bug cannot hide behind a Tsunagi bug.
- **Buffer ring check.** At the end of receive tests, `loop.buffers().available()` must equal the buffer count (no leaked buffer).
- **Name filter.** `./stream_test close` runs only tests whose name contains `close`.

## Reading order for a newcomer

1. [part 3](part-3.md): the tiny framework and helpers. You need them to read anything else.
2. [part 1](part-1.md): "How it works", then `loop_test` and `timer_test` to see the simplest tests.
3. [part 1](part-1.md): the examples, to see the API used for real.
4. [part 2](part-2.md): `socket_test`, `listener_test`, `stream_test`, `udp_test`, and last `modes_test`.
5. [`tests/ARCHITECTURE.md`](../../../tests/ARCHITECTURE.md): the whole picture and the "how to add" recipes.
