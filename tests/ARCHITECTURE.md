# Architecture of the Tsunagi tests and examples

Tsunagi is the io_uring network engine of Ansekai (Ansekai is the game backend platform; HTTP, rooms, plugins and game logic live there, not in Tsunagi). This module is the test suite of Tsunagi plus four example programs. Detailed per-function entries are in `guide/en/tsunagi-tests/` ([README](../guide/en/tsunagi-tests/README.md)). Turkish version: [ARCHITECTURE.tr.md](ARCHITECTURE.tr.md).

## 1. The parts and how they talk

```
tests/CMakeLists.txt
  |-- library tsunagi_test_support (STATIC)
  |       support/test.cpp  (registry, skip, main, FD leak check)
  |       support/net.cpp   (plain socket helpers, open_fds)
  |       support/loop.cpp  (open_loop with retry)
  |       support/big_buffer.cpp  (more than 4 GiB of addresses over 64 MB)
  |       links: tsunagi + Threads
  |
  `-- 11 executables, each = one source file + tsunagi_test_support
        core/  loop_test buffer_test timer_test write_pool_test
        net/   socket_test listener_test stream_test file_test udp_test modes_test
        fs/    fs_test

examples/ (4 programs, link only tsunagi, no test support)
  hello_http  multithread_http  udp_echo  udp_sockperf
```

- Test files include `support/test.hpp` (macros) and, when needed, `support/net.hpp` and `support/loop.hpp`. They never define `main`. The one `main` is in `support/test.cpp`.
- `TSUNAGI_TEST(name)` makes `static void name()` and a static `Registration`. The `Registration` constructor pushes `{name, function}` into `tests()`, a function-local static `std::vector` (so it exists before any registration runs).
- The tests use the public API: `Loop`, `Timer`, `Stream`, `Listener`, `UdpSocket`, `File`, `Address`, the write pool. The other side of a connection is plain Linux sockets from `support/net.cpp`.
- Examples are built and registered next to the tests in `Tsunagi/CMakeLists.txt`, inside `if(PROJECT_IS_TOP_LEVEL)`.

## 2. Main data flows

Build and run:

```
cmake (Tsunagi top project)
  -> add_subdirectory(examples/*) x4
  -> enable_testing(); add_subdirectory(tests)
       tsunagi_add_test(name source) -> add_executable + add_test
                                        TIMEOUT 120, RUN_SERIAL TRUE, -Wall -Wextra
ctest -> runs one executable at a time
```

One executable:

```
main(argc, argv)                       (support/test.cpp)
  for test in tests():                 (source order inside the file)
     skip if argv[1] given and name does not contain it (strstr)
     before = open_fds()
     try   test.function()
     catch Skipped -> print "skip <name>: <reason>"; continue
     TSUNAGI_CHECK(fds_are_back(before))   (100 tries x 1 ms)
     print "ok   <name>"
```

A typical network test:

```
Loop loop(options)            ring on this thread
pair = socket_pair()          plain TCP: pair.client (test) / pair.server (Tsunagi)
Stream s(loop, pair.server)
write_all(pair.client, ...)   plain blocking write
s.on_recv(callback)           callback checks values, may close the stream
loop.run()                    runs until nothing is pending
check loop.buffers().available() == buffer_count
::close(pair.client)
```

Big data: `write_all` / `read_all` run in `std::thread`, because the loop thread must stay free.

Examples: `main` starts worker threads, each owns one `Loop`, one socket and its own client table. With `PortMode::Shared` (SO_REUSEPORT) every worker binds the same port and the kernel spreads connections or packets between workers.

## 3. State and where it lives

- Memory only. There is no database and no config file.
- The test list: `tests()` static vector in `support/test.cpp`, filled before `main`.
- Per test: locals (`Loop`, sockets, counters, `std::deque<std::string>` for strings a write keeps a view of).
- Files on disk: `fs_test.cpp` (`TempFolder`) and `file_test.cpp` (`TempFile`) make temporary files and remove them. `TempFolder` uses `mkdtemp("/tmp/tsunagi_fs_XXXXXX")`; for `TempFile` see the part files.
- The kernel state that matters: the user's locked memory limit (`ulimit -l`), open FDs, huge page pool.
- Tests that call `setrlimit` (`RLIMIT_NOFILE` to 4096, `RLIMIT_MEMLOCK` to 1024 in the zero copy fallback test) must restore it.

## 4. Threads and locks

- There are no mutexes in the support code. A `Loop` belongs to one thread; `post` is the only thread-safe entry (`other_thread_is_rejected` proves the rest is rejected).
- Test threads: `write_all` / `read_all` helper threads in big-data tests; `post` tests start a second thread.
- Examples: one worker thread per loop, nothing shared. `udp_sockperf` has the global `g_packets` counter for packets per second (workers add to it every 100 ms; worker 0 reads and zeroes it every second, relaxed atomics).
- Test executables never run at the same time (`RUN_SERIAL`): rings and zero copy sends share `ulimit -l`.

## 5. How it fails and recovers

- `TSUNAGI_CHECK` failure: print `file:line: check failed: <text>` and `std::abort()`. Later tests of that executable do not run. ctest marks the executable failed.
- FD leak: after the test `main` aborts with `check failed: fds_are_back(before)`. The message names `test.cpp`; the last `ok` line printed shows the test before the leaking one.
- `skip(reason)`: throws `Skipped`; `main` catches, prints, continues. A skipped test is not leak checked. Do not call it from another thread or inside `catch (...)`.
- `open_loop`: retries 300 times, 10 ms apart, only when `Loop` throws `ENOMEM`. Any other error code aborts. After 300 tries it skips with "ulimit -l stays full".
- Hang: a blocking `read_all` with no data and an open peer hangs until the 120 s ctest timeout.
- Machine-dependent tests (huge pages) accept the expected error codes (`ENOMEM`, `EINVAL`) or skip.

## 6. Security boundaries

This module has no users and no network input from outside; it talks only to loopback.

- `support/net.cpp` always uses `INADDR_LOOPBACK` (and `in6addr_loopback` for IPv6), never a public address.
- It trusts nothing about Tsunagi: the test side is plain system calls on purpose.
- What it checks: no leaked FDs, no leaked receive buffers, correct data and order, cancel and destroy safety (callbacks must not run after destroy, a loop can die with retired operations).
- The HTTP examples are demos: they do not limit request size and do not parse bodies. Do not use them as a server.

## 7. Performance limits

- Timer tests use real time with 10 to 60 ms windows. `every_keeps_its_period` (upper bound 260 ms) and `catch_up_mode_runs_missed_ones` (upper bound 95 ms) may be flaky on a loaded machine.
- Other timing: `usleep(10000)` after closing a peer, a 100 ms poll, a 200 ms timer. `shared_udp_port_gets_packets_on_every_socket` depends on kernel hashing.
- `open_fds` looks only at FD numbers below `kMaxCheckedFd` (4096).
- The FD check waits at most about 100 ms (`kFdRetries` 100 x `kFdRetryUs` 1000 us); `open_loop` waits at most about 3 s.
- Examples: `kEntries` 256 (HTTP) or 1024 (UDP), `kMaxWorkers` 16; `multithread_http` uses 16 fixed workers pinned to CPU N and asks for huge pages; the UDP examples use `clamp(hardware_concurrency/2, 1, 16)` workers.
- Both HTTP examples use port 8080 (`udp_echo` 9000, `udp_sockperf` 9001), so run one HTTP example at a time.

## 8. How it is tested

The module is the tests. Files and what they cover:

| File | Covers |
|---|---|
| `core/buffer_test.cpp` | receive buffer pool, huge page modes, bad buffer count |
| `core/loop_test.cpp` | run, tick, completion dispatch, stop, exceptions, `post`, thread rule, `cpu` pinning, SQPOLL |
| `core/timer_test.cpp` | `after`, `every`, skip and catch-up, stop, destroy, move, ordering |
| `core/write_pool_test.cpp` | size classes, overflow to heap, hard limit, release once, send of pool data |
| `fs/fs_test.cpp` | async read/write, offsets, errors as codes, make/rename/remove, drop and move |
| `net/file_test.cpp` | sending a file (whole, part, short, missing, broken, cancel) |
| `net/socket_test.cpp` | `Address`, move and close, port sharing, bind addresses |
| `net/listener_test.cpp` | multishot and single accept, out of FDs, IPv6, backlog, keep-alive |
| `net/stream_test.cpp` | receive, write order, zero copy, coalesced, shutdown, limits, pause |
| `net/udp_test.cpp` | multishot receive, also after an error, truncation, send order, IPv6, pending bytes |
| `net/modes_test.cpp` | 32 combinations of engine options with the same traffic |
| `support/*` | not tested directly; used by all of the above |

Run: `ctest` in the build folder, or one executable by hand, optionally with a name filter: `./loop_test posts`. A typo in the filter runs nothing and still exits 0.

Some tests (`a_loop_can_go_once_its_post_ran`) are race tests that fail only by crash or sanitizer; run them under ASan or TSan sometimes.

## 9. How to add or change

1. New test in an existing file: add `TSUNAGI_TEST(my_name) { ... }` at the end. Use `Loop loop(kSmallLoop)` (or `open_loop` for much locked memory), `socket_pair()`, `TSUNAGI_CHECK`. Close every raw FD. After `close()` or destroy of a Tsunagi object call `loop.run()` once more so cancels finish.
2. New test file: create `tests/<folder>/<name>_test.cpp` including `"tsunagi/tsunagi.hpp"` and `"support/test.hpp"`; no `main`. Add `tsunagi_add_test(<name>_test <folder>/<name>_test.cpp)` to `tests/CMakeLists.txt`.
3. New helper used by many tests: declare in `support/net.hpp` (or `loop.hpp`), define in the `.cpp`; helpers used in one file go in its anonymous namespace.
4. New support source file: add it to `add_library(tsunagi_test_support STATIC ...)`.
5. Test for a feature that may be missing on a kernel: catch `std::system_error`, accept the expected code, call `tsunagi::test::skip("reason")` before opening FDs.
6. New example: `examples/<name>/CMakeLists.txt` like the others, plus `add_subdirectory(examples/<name>)` in `Tsunagi/CMakeLists.txt` inside the top-level block.
7. Slow machines: change `kFdRetries`/`kFdRetryUs` (`test.cpp`) or `kRetries`/`kRetryUs` (`loop.cpp`). Never remove `RUN_SERIAL`.
8. Pitfalls: use `std::deque<std::string>` where a write holds a view of the string; `reserve` a vector that callbacks index into (`many_listeners_work_together`); incremental buffer mode cannot do multishot receive (`ENOTSUP`), use `RecvMode::Single` and re-arm; data given to `File::write` by reference must live until the callback.
9. Add a line under Unreleased in `CHANGELOG.md` of the touched repo when a feature changes (project rule).
