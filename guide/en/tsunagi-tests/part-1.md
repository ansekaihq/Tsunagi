# tsunagi-tests — part 1: examples, test build, test support and the core/fs/file tests

## What this part is

Tsunagi is the io_uring network engine of the Ansekai project. (Ansekai is the game backend platform. Tsunagi is only the engine under it: loops, sockets, timers, files. HTTP, rooms, plugins and game logic live in Ansekai, not here.) io_uring is the Linux kernel interface where you put requests in a ring (a queue shared with the kernel) and the kernel puts the results in another ring.

This part has three groups of files:

1. Four small example programs in `Tsunagi/examples` (an HTTP hello server, a multi-thread HTTP server, a UDP echo server, a UDP sockperf responder). They show how to use the public API.
2. The test build file `Tsunagi/tests/CMakeLists.txt`, which says how every test becomes its own executable.
3. The first half of the tests: `core/buffer_test.cpp`, `core/loop_test.cpp`, `core/timer_test.cpp`, `core/write_pool_test.cpp`, `fs/fs_test.cpp` and `net/file_test.cpp`.

The shared helper files in `Tsunagi/tests/support` (the test macros, the socket helpers, `open_loop`) are not part of this chunk, but the tests use them all the time. They are explained briefly in "How it works" so you can read the tests. Their own full entries are in another part of this guide (unclear: which part number, the plan has them in chunk 2 of this module).

There is no test framework such as GoogleTest. The project has a tiny own one: a test is a function registered before `main`, `main` runs them one by one, and a failed check calls `std::abort`.

## How it works from start to finish

Tests:

```
cmake (Tsunagi/CMakeLists.txt, only when tsunagi is the top project)
  add_subdirectory(tests)
    tsunagi_test_support  (static lib: test.cpp net.cpp loop.cpp big_buffer.cpp)
    tsunagi_add_test(name source) x 11  -> 11 executables, 11 ctest tests
ctest runs one executable at a time (RUN_SERIAL, TIMEOUT 120)
  executable main()  (support/test.cpp)
    for every registered TSUNAGI_TEST:
        before = open_fds()
        run the function          (SKIP if it throws Skipped)
        wait until open_fds() == before   (FD leak check)
        print "ok   <name>"
```

Every test file does `TSUNAGI_TEST(some_name) { ... }`. The macro declares a static function and a static `Registration` object. The object is built before `main` starts and pushes the name and the function into a list. So the order of tests in a file is the order of the source (inside one file).

If you pass an argument to the executable, only tests whose name contains it run: `./loop_test posts` runs `posts_keep_their_order` and `post_*` tests.

A typical network test looks like this:

```
Loop loop(options);                 // one io_uring ring on this thread
auto pair = socket_pair();          // two plain connected TCP fds: client, server
Stream stream(loop, pair.server);   // tsunagi wraps the server side
write_all(pair.client, "abc");      // plain blocking write from the test side
stream.on_recv([&](RecvResult c){ ... stream.close(); });
loop.run();                         // runs until nothing is pending
::close(pair.client);
```

The test side uses plain blocking system calls on purpose, so a bug in Tsunagi cannot hide behind a bug in the test.

Support words used below:
- `TSUNAGI_CHECK(x)`: if `x` is false, print file, line and the text, then `abort`. It works in release builds too (unlike `assert`).
- `TSUNAGI_TEST(name)`: define and register a test.
- `tsunagi::test::skip(reason)`: throw a private exception; `main` prints `skip <name>: <reason>` and goes on.
- `open_loop(options)`: build a `Loop`, retry up to 300 times, 10 ms apart, if the kernel says ENOMEM (locked memory, `ulimit -l`, is full). Skips the test if it never works.
- `socket_pair()`, `write_all()`, `read_all()`, `port_of()`, `random_bytes()`, `send_packet()`, `open_fds()`: plain-socket helpers.

Examples:

```
main() -> (some) worker threads, one Loop each, nothing shared
  worker: Loop -> Listener/UdpSocket -> callbacks -> loop.run()
```

Each worker owns its loop, its socket and its client table, so no locks are needed. With `PortMode::Shared` (SO_REUSEPORT) every worker binds the same port and the kernel spreads the connections or the packets between them.

## Files

### `Tsunagi/examples/hello_http/CMakeLists.txt` — build of the hello_http example

Makes the executable `hello_http` from `main.cpp`, links the `tsunagi` library privately and turns on `-Wall -Wextra`. It does not link Threads because this example has one thread. The top `Tsunagi/CMakeLists.txt` adds it with `add_subdirectory(examples/hello_http)` (only when Tsunagi is not a subproject).

### `Tsunagi/examples/hello_http/main.cpp` — the smallest HTTP server

A one-thread server on port 8080. Every request that ends with an empty line gets the same fixed "Hello, World!" answer. It shows `Loop`, `Listener`, `Stream`, `on_accept`, `on_recv` and `write`.

#### Using declarations
`AcceptResult`, `Listener`, `RecvResult`, `Stream` from `tsunagi::net::tcp`. Short names for the code below.

#### `kPort` (8080)
The TCP port to listen on.

#### `kEntries` (256)
Size of the io_uring ring (number of submission entries) given to `LoopOptions::entries`.

#### `kCpu` (0)
CPU number the loop thread is pinned to (`LoopOptions::cpu`).

#### `kHeaderEnd` ("\r\n\r\n")
The bytes that end the header part of an HTTP request. The server treats one of these as "one request is complete". It does not read bodies.

#### `kResponse`
The full fixed HTTP/1.1 200 answer, with `Content-Length: 13` and `Connection: keep-alive`, body `Hello, World!`. It is a `string_view` of a literal, so it lives for the whole program. That is why zero copy sends of it are safe and why the write pool is turned off.

#### `struct Client`
One connection plus the bytes of the request that arrived so far.
- `stream`: the `Stream` (the tsunagi wrapper of an accepted TCP socket).
- `request`: text collected from `on_recv` pieces. A request can arrive in pieces, and one chunk can hold more than one request.

#### `main()`
Flow:
1. Builds `tsunagi::Loop` with `entries = 256`, all three write pool counts 0 (`write_small_count`, `write_medium_count`, `write_large_count`), `cpu = 0`. A zero count turns that write-pool size class off. The comment says the responses are constants, so a pool would only waste memory.
2. `Listener::listen(loop, kPort)` opens the listening socket.
3. `clients` is an `unordered_map<int, Client>` keyed by the file descriptor number.
4. `listener.on_accept(...)`: for every result. If the result has an error, print it to `cerr` and return. Otherwise take `result->fd()`, move the `Stream` into `clients` (`emplace`) and set `on_recv` on the stored stream.
5. In `on_recv`: if the result is an error, or the buffer is empty (the peer closed), `clients.erase(fd)`, which destroys the `Stream` and so closes the connection. Otherwise append the data (`data->data()` is a string_view of the buffer) to `client.request`, then in a loop: while `kHeaderEnd` is found, erase everything up to and including it and call `client.stream.write(kResponse)`.
6. Prints the URL and calls `loop.run()`, which only returns when nothing is pending any more (in practice never, because the listener always waits).

Edge cases and traps:
- The `on_recv` lambda captures `fd` and looks the client up again with `clients.at(fd)` instead of capturing a reference, because `unordered_map` can rehash and the erase happens inside the callback of that same stream. Erasing the stream inside its own callback is allowed here (the code relies on it).
- Binary or huge requests with no `\r\n\r\n` grow `request` without limit. It is an example, not a hardened server.
- It uses a plain (non-multishot) receive, the default `RecvMode`.

### `Tsunagi/examples/multithread_http/CMakeLists.txt` — build of the multithread_http example

Same as hello_http but it first does `find_package(Threads REQUIRED)` and links `Threads::Threads` too, because it starts `std::jthread`s.

### `Tsunagi/examples/multithread_http/main.cpp` — HTTP server with one loop per thread

Same HTTP idea as hello_http, but 16 worker threads, each with its own loop, its own listener on the same port, and its own response text ("Hello from worker N"). Shows `PortMode::Shared`, `HugePageMode::Hugetlb` and `RecvMode::Multishot`.

#### Using declarations
Same four as hello_http.

#### `kPort` (8080), `kEntries` (256), `kHeaderEnd`
Same meaning. The comment on `kEntries` says rings are locked memory and the default size runs out with many threads.

#### `struct Client`
Same as in hello_http: `stream` and `request`.

#### `make_response(unsigned id)`
Builds the HTTP response string for worker `id` with `std::format`: body `"Hello from worker {id}\n"`, correct `Content-Length` computed from the body size. Returns `std::string`. Called once per worker in `worker`. Pure function, no side effects.

#### `worker(unsigned id)`
The whole life of one worker thread.
1. `Loop` with `entries = 256`, the three write pool counts 0, `cpu = id` (so worker N sits on CPU N), and `huge_page_mode = HugePageMode::Hugetlb` (the receive buffer ring uses huge pages and the loop construction throws if the huge page pool cannot serve it).
2. `Listener::listen(loop, kPort, {.port_mode = PortMode::Shared})`. Shared means SO_REUSEPORT: all workers bind the same port, the kernel spreads new connections.
3. Builds the response once, creates `clients`.
4. `on_accept` like hello_http. The `on_recv` lambda captures `&clients`, `&response`, `fd`. Writes the shared per-worker `response` string. A comment says zero copy costs more than it saves on a response this small.
5. `on_recv` is registered with `tsunagi::RecvMode::Multishot`: one receive request in the kernel keeps giving data, instead of one request per read.
6. `loop.run()`.

Note: because the write goes from `response` (a `std::string` owned by the worker), the string must live as long as the sends; it does, because it lives until the end of `worker`.

#### `main()`
Sets `count = 16` (the original idea `std::max(std::thread::hardware_concurrency(), 1u)` is left as a comment, so the `<algorithm>` include is for that). Starts `count` `std::jthread`s. Each thread runs `worker(id)` inside a try block that catches `std::system_error` (for example the ring could not be created because the locked memory limit is full, or huge pages are missing) and prints `worker N failed`. Prints how many workers listen. `main` then ends, and the `jthread` destructors join, so the process stays alive while workers run.

Trap: with CPU pinning `cpu = id`, a machine with fewer than 16 CPUs makes the higher workers fail (what exactly happens is decided by `Loop`; unclear from this file).

### `Tsunagi/examples/udp_echo/CMakeLists.txt` — build of the udp_echo example

Same pattern: Threads, one executable `udp_echo`, link `tsunagi` and `Threads::Threads`, `-Wall -Wextra`.

### `Tsunagi/examples/udp_echo/main.cpp` — UDP echo server

Sends every packet back to its sender, on port 9000, with several worker threads.

#### Using declarations
`RecvResult` and `UdpSocket` from `tsunagi::net::udp`.

#### Constants
- `kPort` = 9000.
- `kMaxWorkers` = 16: upper limit of threads.
- `kEntries` = 1024: ring size.
- `kBufferCount` = 1024: how many receive buffers the loop's buffer ring has.
- `kBufferSize` = 2048: size of each. The comment says it is enough for a normal packet, a bigger one comes with the truncated flag set.

#### `worker(unsigned id)`
1. Builds a `Loop` with those sizes, write pool counts 0, `cpu = id`.
2. `UdpSocket::bind(loop, kPort, {.port_mode = PortMode::Shared})`. All workers bind the same port; the comment says the kernel picks a worker by the address of the sender (so one sender always gets one worker).
3. `socket.on_recv(...)`: on error print and return. Otherwise `socket.send_to(std::move(packet->data), packet->from)`. `packet->data` is a receive `Buffer` and `packet->from` is the sender address. Moving the buffer into `send_to` means no copy: the socket keeps the buffer alive until the packet is sent.
4. `loop.run()`.

#### `main()`
`count = std::clamp(hardware_concurrency() / 2, 1u, kMaxWorkers)`, starts `count` jthreads running `worker`, catches `std::system_error` per thread, prints the count and `udp://localhost:9000`.

### `Tsunagi/examples/udp_sockperf/CMakeLists.txt` — build of the udp_sockperf example

Same pattern, executable `udp_sockperf`.

### `Tsunagi/examples/udp_sockperf/main.cpp` — answers sockperf and prints packets per second

sockperf is a network latency tool. This program answers its "ping-pong" packets and prints how many packets arrive per second. Port 9001.

#### Constants
- `kPort` = 9001, `kMaxWorkers` = 16, `kEntries` = 1024, `kBufferCount` = 1024.
- `kBufferSize` = 512: sockperf packets are small, and a small ring stays in the CPU cache (comment).
- `kHeaderSize` = 14: a sockperf packet shorter than this is ignored.
- `kFlagsOffset` = 9: byte index of the flags byte inside the packet.
- `kClientFlag` = 0x01: the client ignores packets that still have this flag; the server clears it on the reply.
- `kPongFlag` = 0x02: the client waits for a reply to this packet; the server only answers packets that have it.

(The layout of the sockperf header comes from these constants only; unclear: the full header format.)

#### `g_packets`
`std::atomic<uint64_t>`, the packets of all workers since the last report. Workers add their local counts to it every 100 ms. Worker 0 reads and zeroes it every second (`exchange(0)`). All accesses use `memory_order_relaxed`.

#### `worker(unsigned id)`
1. Same `Loop` and shared-port `UdpSocket` as `udp_echo`, with `kBufferSize` 512.
2. Local counter `packets`, one per worker. The comment says a shared counter would slow down every packet.
3. `on_recv`: on error print; else `packets++`; if the packet is shorter than `kHeaderSize` return; take `char &flags = packet->data.mutable_data()[kFlagsOffset]`; if `kPongFlag` is not set return (no answer); otherwise `flags &= ~kClientFlag` (change the byte in place) and `send_to(std::move(packet->data), packet->from)`. So the same memory is sent back, no copy.
4. A `Timer publish(loop)` with `every(100ms, ...)` adds the local `packets` to `g_packets` (relaxed) and resets it.
5. A `Timer report(loop)`; only if `id == 0`, `report.every(1s, ...)` prints `g_packets.exchange(0) packets/s`. For other workers the `report` timer object exists but is never armed.
6. `loop.run()`.

Both timers are locals of `worker` and live until `run()` returns, which is required: destroying a timer cancels it.

#### `main()`
Same as `udp_echo`: clamp, jthreads, try/catch, message with `udp://localhost:9001`.

Edge: the count is only the packets received, including ones that are not answered.

### `Tsunagi/tests/CMakeLists.txt` — how tests are built

#### Library `tsunagi_test_support`
A static library from `support/test.cpp`, `support/net.cpp`, `support/loop.cpp`, `support/big_buffer.cpp`. Its include directory is `tests/` itself (`PUBLIC .`), which is why tests write `#include "support/test.hpp"`. It links `tsunagi` and `Threads::Threads` publicly, so every test gets both.

#### Function `tsunagi_add_test(name source)`
"Every file is one executable and one test" (the comment). It:
1. `add_executable(name source)`.
2. links `tsunagi_test_support` privately and adds `-Wall -Wextra`.
3. `add_test(NAME name COMMAND name)` for ctest.
4. Sets `TIMEOUT 120` seconds and `RUN_SERIAL TRUE`. The comment explains why: rings and zero copy sends share the `ulimit -l` (locked memory limit) of the user, and tests that run together take it from each other.

#### The 11 registrations
`loop_test`, `buffer_test`, `timer_test`, `write_pool_test` (core folder), `socket_test`, `listener_test`, `stream_test`, `file_test`, `udp_test`, `modes_test` (net folder), `fs_test` (fs folder). Adding a new file is one more line.

### `Tsunagi/tests/core/buffer_test.cpp` — receive buffers and huge pages

Tests `tsunagi::Buffer` (a received chunk that gives its slot back to the loop's buffer ring when it dies), `BufferMode`, and `HugePageMode`. Every test is run through `main` in `support/test.cpp`.

#### `mapping_field(address, field)` (anonymous namespace)
Reads `/proc/self/smaps` and returns the number (in kB) of the named field, for example `KernelPageSize`, of the memory mapping that contains `address`. The parser reads lines; a line shaped like `start-end ` starts a new mapping and sets `inside` if the address is in it; a line starting with `field:` while inside returns its number. Returns -1 if not found. Used only by `page_size_of`.

#### `page_size_of(HugePageMode mode)` (anonymous namespace)
Builds a small loop (64 entries, 16 buffers of 2048 bytes) with the given huge page mode, makes a socket pair, writes one byte `x` from the client, closes the client, then receives on a `Stream`. In the first non-empty `on_recv` it asks `mapping_field` for `KernelPageSize` of the memory of the received data. So it tells you what page size the receive buffer memory has. Returns kB (4 = normal page, 2048 = 2 MB huge page) or -1. Can throw `std::system_error` from the `Loop` constructor (that is what the hugetlb test catches).

#### Test `empty_buffer_has_no_data`
A default `Buffer` is `empty()`, `size() == 0`, `data()` is empty. Checks the default state.

#### Test `buffer_goes_back_once`
Receive "abc" and move the received `Buffer` out of the callback into `kept`; close the stream. After `run`, `kept.data() == "abc"` and the ring has 3 of 4 buffers available (`loop.buffers().available()`), so a held buffer keeps its slot. Move-construct `moved` from `kept`: `kept` is empty and available stays 3 (a move does not give back). Assigning `Buffer()` to `moved` returns the slot: available 4. So the slot goes back exactly once.

#### Test `mutable_data_changes_the_bytes`
In `on_recv`, `chunk->mutable_data()[1] = 'X'` and then `data() == "aXc"`. `mutable_data` allows in-place change (the udp_sockperf example uses this).

#### Test `incremental_buffers_share_memory`
Loop with `BufferMode::Incremental` (one big kernel buffer is cut into many small pieces as data arrives, so several `Buffer`s can share one memory block). A writer thread sends 64 KB of random data in 37-byte pieces. The receiver keeps pieces in `held`; when 3 are held it appends them to `result` and clears `held`. At the end of stream (empty chunk) it closes. After `run` and `join` it adds what is still held. Checks `result == data` and all 4 buffers are available again. It proves: holding small pieces of a shared buffer works, order is kept, and memory is given back after all pieces die.

#### Test `off_mode_uses_normal_pages`
`page_size_of(HugePageMode::Off) == 4`.

#### Test `hugetlb_mode_uses_huge_pages`
`page_size_of(Hugetlb) == 2048`. If the loop throws, the code must be ENOMEM (empty pool) or EINVAL (kernel without hugetlbfs), otherwise the test fails; then it calls `skip` with a matching reason. So this test is skipped on machines without huge pages.

#### Test `auto_mode_never_fails_for_an_empty_pool`
`HugePageMode::Auto` gives page size 4 or 2048, and never throws.

#### Test `hugetlb_mode_fails_above_the_pool`
Asks for 32768 buffers of 64 KB (the comment says 1024 huge pages, 2 GB) with `Hugetlb`. If the loop is built, the test skips (the pool is bigger than the request). If it throws, the code must be ENOMEM or EINVAL. Then with `Auto` the same sizes must work and `loop.buffers().huge_pages()` must be false (it fell back to normal pages).

#### Test `bad_buffer_count_throws`
`buffer_count = 3` (not a power of two) must throw `std::system_error` from the `Loop` constructor. (The rule behind it is in the Loop code; this test only shows 3 is rejected.)

### `Tsunagi/tests/core/loop_test.cpp` — the event loop

Tests `tsunagi::Loop`: `run`, `wait`, `stop`, `next_tick`, `post`, `get_sqe`, `cancel`, completion dispatch, exceptions, thread rules, CPU pinning, SQPOLL.

A `Completion` (`tsunagi::detail::Completion`) is the base class with a virtual `complete(int res, uint32_t flags)`; the loop calls it for each finished io_uring request (CQE, completion queue entry). `get_sqe(&completion)` gives a submission slot (SQE) and ties the completion to it.

#### `class TestCompletion` (anonymous namespace)
A `Completion` for tests. `complete` increments `calls` and, if `function` is set, calls it with `res` and `flags`. Used everywhere below.

#### `struct Pipe` (anonymous namespace)
RAII wrapper of `::pipe`. The constructor checks it worked, the destructor closes both ends. A read on `fds[0]` that nobody writes is the trick used in many tests to keep a request pending forever, so the loop sleeps.

#### `small_loop(entries = 64)` (anonymous namespace)
Returns `LoopOptions` with `entries`, `buffer_count = 16`, `buffer_size = 2048`.

#### Test `empty_run_returns`
A loop with nothing pending: `run()` and `wait()` return at once.

#### Test `ticks_run_in_order`
`next_tick` queues a function for the next loop turn. A tick queued from inside a tick runs after the ones already queued. Expected order 1, 2, 3.

#### Test `completion_is_dispatched`
One NOP (does nothing) request; `run()` calls `complete` once.

#### Test `full_queue_is_submitted`
Ring of 8 entries; 5000 NOPs are requested before `run`. `get_sqe` must submit and make room by itself. All 5000 are completed.

#### Test `completion_can_rearm`
A completion that asks for a new NOP in its own callback until `calls` reaches 1000. Re-arming inside a callback works.

#### Test `multishot_counts_pending_until_cancel`
A multishot poll (one request, many events) on a pipe. Each event has `IORING_CQE_F_MORE` set. The callback reads the byte and writes the next one until 3 events, then `loop.cancel(&poll)`. Expected: 3 events, 4 calls in total (the last one is the final completion after the cancel, without MORE). It shows the loop counts a multishot request as pending until its last CQE, so `run` does not return early and does not hang.

#### Test `stop_in_completion_leaves_pending`
A read on an empty pipe stays pending; a NOP calls `loop.stop()`. After `run`: NOP called once, read called 0 times. `stop` ends `run` even with pending requests.

#### Test `stop_in_tick_does_not_block`
Same but `stop` is called from a `next_tick`. `run` must return and not block waiting for the pipe.

#### Test `exception_does_not_dispatch_twice`
Two NOPs; the first completion throws `std::runtime_error`. The first `run` rethrows. The second `run` must still call the second completion exactly once, and the first exactly once. So a throwing callback does not make the loop re-dispatch the same CQE.

#### Test `exception_in_tick_keeps_the_rest`
A tick throws, the next tick must still run on the second `run` (count == 1).

#### Test `ticks_do_not_starve_io`
A tick that re-queues itself forever (`spin`) plus a read on a pipe; another thread writes a byte after 50 ms; the read callback stops the loop. The read must complete: busy ticks may not block I/O.

#### Test `blocked_loop_wakes_for_io`
A loop sleeping in the kernel (only a pending read) wakes when another thread writes to the pipe after 50 ms. Checks the byte read is `x`.

#### Test `other_thread_is_rejected`
A loop is bound to the thread that uses it. Another thread calls `get_sqe` and then `loop.wait()`; `wait` must throw `std::system_error`. (Note: `get_sqe` itself from the other thread is called in the test before `wait`; only the throw of `wait` is checked.)

#### Test `cpu_option_pins_the_thread`
In a new thread, `Loop` with `.cpu = 0`; afterwards the thread's CPU affinity has exactly one CPU and it is CPU 0. So the constructor pins the calling thread.

#### Test `post_runs_on_the_loop_thread`
`post` is the thread-safe way to hand a function to the loop. A read keeps the loop asleep; another thread posts a function after 30 ms; the function records its thread id and calls `stop`. Expected: it ran on the thread that called `run`.

#### Test `posts_keep_their_order`
Another thread posts 10000 functions; each pushes its index; the last one stops the loop. Checks all 10000 ran in the same order.

#### Test `a_loop_can_go_once_its_post_ran`
Repeated 2000 times. Another thread posts two functions; the second stops the loop. After `run`, the main thread destroys the loop (`loop.reset()`) while the other thread may still be finishing the second `post`. The comment explains: whoever waits for a posted function may destroy the loop as soon as it ran, so `post` must not touch the loop after that; the first post wakes the loop, which can take the second function before the wake was written. This is a race test; a failure shows as a crash or a sanitizer report.

#### Test `post_can_come_before_run`
`post` before `run` on the same thread: runs once and stops the loop.

#### Test `post_does_not_keep_run_alive`
With nothing pending, `run` and `wait` return even though `post` exists (the post machinery must not count as pending work). (The test body has no post call itself; it only checks an idle loop returns, the same as `empty_run_returns`.)

#### Test `post_works_with_sqpoll`
Same idea as `post_runs_on_the_loop_thread` but with `SubmitMode::Sqpoll` (a kernel thread polls the submission ring, so `io_uring_enter` is not always needed). Post from another thread, expect count 1.

### `Tsunagi/tests/core/timer_test.cpp` — timers

Tests `tsunagi::Timer`: `after`, `every`, `stop`, `active`, `TimerMode` (skip or catch-up), moving, destroying inside a callback.

#### `kSmallLoop` and `milliseconds_since(start)` (anonymous namespace)
`kSmallLoop` is the usual 64 entries, 16 buffers of 2048. `milliseconds_since` returns the milliseconds since a `steady_clock` time as a `double`. `Clock` is an alias for `std::chrono::steady_clock`.

#### Test `after_runs_once_on_time`
`after(30ms, ...)` runs once, not before 30 ms, and `active()` is true after arming and false after the run.

#### Test `every_keeps_its_period`
`every(10ms)`, stop after 20 runs. Time between 200 and 260 ms. Comment: times are absolute, so small delays of runs do not add up (drift free).

#### Test `skip_mode_drops_missed_runs`
Default mode. The first run sleeps 55 ms (blocking the loop), run 3 stops the timer. Runs must be 3 and total time at least 70 ms. The comment says the next run was already armed and comes late; the third one is a full period after it. So in the default (skip) mode, missed runs are dropped, not repeated.

#### Test `catch_up_mode_runs_missed_ones`
Same with `TimerMode::CatchUp`: the first run sleeps 55 ms; stop at run 6. Total time must be below 95 ms, so the missed runs came one after the other without waiting.

#### Test `runs_never_overlap`
Period 1 ms, each run sleeps 3 ms and sets an `inside` flag; `TSUNAGI_CHECK(!inside)` at the start. 5 runs. Callbacks never run nested.

#### Test `stop_keeps_it_from_running`
`after(10ms, fail)`, then `stop()` twice (stopping twice is allowed), `active()` false, `run()` returns without the callback.

#### Test `destroyed_timer_does_not_run`
A timer armed with `every(1ms)` is destroyed in an inner scope; `run` must not call it.

#### Test `loop_can_die_with_a_stopped_timer`
A stopped timer and then the loop dies (the timer is declared after the loop, so it dies first; the check is that the end of the scope is safe).

#### Test `calling_again_replaces_the_timer`
`after(5ms, fail)` then `after(10ms, count)`: the second call replaces the first. Runs == 1.

#### Test `after_can_arm_itself_from_its_callback`
A `std::function` callback that re-arms `after(1ms, callback)` until 5 runs.

#### Test `timer_can_die_in_its_callback`
A one-shot timer and a repeating one are held by `unique_ptr`; their own callbacks `reset()` them. Safe, both end up null.

#### Test `timer_can_move_while_active`
`Timer moved = std::move(timer)` while armed: `moved.active()` true, the old one false, and the callback still runs once.

#### Test `many_timers_run_in_time_order`
5 timers created in reverse (index 4 first, delay `(index+1) * 5ms`). Run order must be 0, 1, 2, 3, 4. The vector is `reserve`d so the `Timer` objects do not move while armed.

#### Test `timer_works_with_sqpoll`
Timer `every(2ms)` with `SubmitMode::Sqpoll`, 5 runs.

### `Tsunagi/tests/core/write_pool_test.cpp` — the write buffer pool

The write pool is a set of pre-made send buffers in three size classes: small (`kWriteSmallSize`, 4 KB), medium (`kWriteMediumSize`, 64 KB) and large (`kWriteLargeSize`, 1 MB). `loop.allocate(size)` returns a `WriteBuffer` (an optional-wrapped handle with `append`, `resize`, `view`, `data`, `size`, `capacity`, `clear`, `pooled`). If the right class is full, it tries a bigger class, then the heap ("overflow"), up to `write_overflow_limit` bytes. `loop.write_stats()` shows `pool_allocations`, `overflow_allocations`, `overflow_bytes`, `failed_allocations`.

#### `kTinyPool` and `kRegisteredPool` (anonymous namespace)
- `kTinyPool`: 2 small slots, 1 medium, 1 large, `write_overflow_limit = 8192`. Four slots in total; the heap takes at most 8 KB.
- `kRegisteredPool`: 8 small, 2 medium, 0 large, `registered_buffers = true` (the pool memory is registered with the kernel, which `WriteMode::ZctxFixed` needs).

#### Test `buffer_builds_data_like_a_string`
`allocate(100)` returns a pooled buffer with capacity 4 KB (small class). `append` twice gives `"hello world"`; `data()[0] = 'H'`; `resize(5)` gives `"Hello"`; `clear()` makes the size 0.

#### Test `append_refuses_what_does_not_fit`
Appending or resizing to more than the capacity returns false and changes nothing (size stays 0).

#### Test `size_picks_the_class`
Sizes 4 KB, 4 KB + 1, 64 KB + 1 give capacities small, medium, large.

#### Test `full_class_moves_to_a_bigger_one`
After the 2 small slots are taken, a third `allocate(10)` is still pooled but with the medium capacity.

#### Test `released_slot_is_used_again`
Take all 4 slots (`pool_allocations == 4`), release them, allocate again: pooled and zero overflow allocations.

#### Test `full_pool_overflows_to_the_heap`
With all 4 slots held, `allocate(5000)` returns a non-pooled buffer of capacity exactly 5000 (it could not use a slot because they are all taken). `overflow_allocations == 1`, `overflow_bytes == 5000`; after reset `overflow_bytes == 0`.

#### Test `data_bigger_than_a_slot_uses_the_heap`
A pool with one slot per class and a request of 2 MB (bigger than the large class): heap, not pooled.

#### Test `overflow_limit_is_a_hard_limit`
Pool full, limit 8192. First 6000 works; second 6000 returns an empty optional and `failed_allocations == 1`. After releasing the first, 6000 works again.

#### Test `pool_can_be_turned_off`
All counts 0, limit 1024: `allocate(100)` is a heap buffer; `allocate(2000)` fails (over the limit).

#### Test `moved_buffer_is_released_once`
Moving a `WriteBuffer` leaves the old one with size 0, the new one keeps the data; destroying the old does not free the slot (still `"abc"`). Assigning a new buffer and then `WriteBuffer()` frees the slots; four allocations later still have no overflow. Guards against double release or leak on move.

#### Test `pool_data_reaches_the_peer_in_every_mode`
For each `WriteMode` (Normal, Zctx, ZctxFixed, Coalesced): open a loop (via `open_loop`, which may skip), make a socket pair and a `Stream`, allocate 8 buffers of 4096 random bytes (seed = index), `stream.write(std::move(buffer), {}, mode)`, drop the buffers. A reader thread reads everything with `read_all`. After `run`: data equal, `stream.pending_bytes() == 0`, and a new allocation is pooled (slots came back). The comment says the memory of every buffer is gone after the block; the stream must keep it. (Zctx = zero copy send; ZctxFixed = zero copy from registered memory; Coalesced = small writes joined; the exact meaning is in the Stream code, unclear from this file.)

#### Test `slot_returns_after_the_write`
One small slot only. Write with `Zctx`, drop the handle. The kernel still has it, so a new `allocate(10)` is not pooled. After `run` it is pooled again. A zero copy send holds the slot until the kernel's second notification.

#### Test `heap_buffer_can_be_sent`
Pool off, `registered_buffers = true`; a 1 MB heap buffer is sent with `ZctxFixed`. The comment says heap memory is not registered, so the mode falls back to normal zero copy. Data equal and `overflow_bytes == 0` after.

#### Test `closed_stream_frees_its_buffers`
`kTinyPool`. Four buffers are written to a stream, then the stream is destroyed in the same scope before `run`. The callbacks must get an error (cancelled > 0) and all four pool slots are free afterwards.

#### Test `udp_sends_pool_data`
For Normal, Zctx, ZctxFixed: a `UdpSocket` server and client bound to port 0 (any free port). The client `send_to`s a pool buffer "from the pool" to `127.0.0.1` and the server's port; the server receives and closes both sockets. Checks the text. (Coalesced is not tested for UDP.)

### `Tsunagi/tests/fs/fs_test.cpp` — async files

Tests `tsunagi::fs`: `File::open`, `File::read`, `File::write`, `File::sync`, `File::pending`, `File::fd`, the free functions `make_directory`, `rename`, `status`, `remove`. Results are `std::expected`-style (`has_value()`, `->`, `*`, `.error()`): `OpenResult`, `IoResult` (bytes), `DoneResult`, `StatusResult` (has `size`, `directory`).

#### `kSmallLoop`, `class TempFolder`, `pattern`, `open_now` (anonymous namespace)
- `TempFolder`: makes a directory with `mkdtemp("/tmp/tsunagi_fs_XXXXXX")`, removes it with `remove_all` in the destructor. `operator/(name)` returns `path + "/" + name`.
- `pattern(size, seed)`: deterministic bytes: `seed + index*31 % 251`. Used to know what should be on disk.
- `open_now(loop, path, options)`: starts `File::open`, runs the loop until it ends, checks it worked and returns the `File`.

#### Test `write_then_read_back`
Writes 3 MB, then `sync`, then reads it back, chained inside callbacks. Everything equal; `file.pending() == 0` at the end.

#### Test `read_stops_at_the_end`
After writing "hello": reading at offset 2 gives 3 bytes "llo"; reading at offset 50 gives 0 (end of file is not an error).

#### Test `a_call_can_move_more_than_four_gigabytes`
One write of 4.06 GiB to `/dev/null` and one read of the same length from a file of holes with a mark in its last 4 bytes. Both must give the whole length, and the mark must land at the end of the buffer. `BigBuffer` makes this possible with 64 MB of memory.

#### Test `many_writes_at_once_land_at_their_offsets`
32 writes of 64 KB, issued in reverse order at their own offsets. More than the 64-entry ring can hold at once? The comment says the loop submits and makes room by itself. After all finish, the file read back matches each part.

#### Test `a_pool_buffer_lives_until_the_write_ends`
`File::write` accepts a `WriteBuffer` moved from `loop.allocate(4096)`; the file keeps it until the write ends; result 4096 and contents match.

#### Test `errors_come_back_as_codes`
Open of a missing file gives `no_such_file_or_directory`. Open with `exclusive` of an existing file gives `file_exists`. Writing through a read-only file gives `bad_file_descriptor`. Errors arrive as `std::error_code`, not as exceptions.

#### Test `an_open_can_refuse_a_symlink`
With `no_follow` a symlink gives `too_many_symbolic_link_levels` (`ELOOP`) and a real file opens. Without it the symlink opens.

#### Test `paths_can_be_made_renamed_and_removed`
`make_directory`, open+write a 12-byte file, `rename`, `status` (size 12, not a directory), `status` of a directory, `status` of the old name gives no-such-file, `remove` the file, then `remove(..., true)` for the directory (the trailing `true` is the recursive flag as used in this test). Three `steps` counted and the folder is gone.

#### Test `a_folder_can_be_synced`
Opens the folder path with `.directory = true` and calls `sync(cb, false)`. (The `false` is the second argument of `sync`; unclear: its exact meaning, probably data-only sync, see `File::sync` in the fs code.)

#### Test `a_dropped_file_stops_its_calls_safely`
Eight 8 MB writes are started from data that dies at the end of the scope, and the `File` is dropped in the same scope. Afterwards `run`: no callback is called (`called` false). The comment says the kernel must not read the data after the stop, so the destructor must cancel and wait.

#### Test `a_callback_can_drop_its_own_file`
A write callback resets the `unique_ptr<File>`, and a `sync` was queued after it. Only 1 call happens (the sync never reports), no crash.

#### Test `a_moved_file_keeps_working`
Start a write, move-construct a second `File`. The write finishes with 5 bytes; the old object has `fd() == -1`; the new one has a valid fd and `pending() == 0`.

#### Test `two_loops_share_one_file`
The owner opens a file. Another thread builds its own `Loop` and makes `File borrowed(loop, owner.fd(), false)` (the `false` means: do not own, do not close the fd) and writes 4096 bytes at offset 4096. Then the owner writes the first part and reads all 8192 bytes. Content equal, and the owner's fd is still open (`fcntl F_GETFD`).

### `Tsunagi/tests/net/file_test.cpp` — sending files over a TCP stream

Tests `Stream::send_file` (the file goes through a pipe with `splice` from the file to the socket, inside the ring; the name "splice" appears in a comment of the last test). Two overloads are used: by path (`send_file(path, [callback])`) and by fd with offset and length (`send_file(fd, offset, length, [callback])`).

#### `kSmallLoop` and `class TempFile` (anonymous namespace)
`TempFile` creates a file with `mkstemp` (`path_` is `/tmp/tsunagi_test_XXXXXX`), writes the given data in the constructor with `write_all`, and in the destructor closes the fd and unlinks the file. `fd()` and `path()` give access. The path buffer is 32 chars, enough for the 25-char pattern.

#### Test `file_by_path_arrives_whole`
8 MB of random data, `send_file(path, cb)`; a reader thread reads 8 MB with `read_all`. The callback result equals the size and the bytes match.

#### Test `part_of_a_file_is_sent`
`send_file(fd, 1000, 5000, cb)` sends bytes 1000 to 5999; callback count 5000; received equals `data.substr(1000, 5000)`.

#### Test `file_takes_its_turn_between_writes`
`write("head", Coalesced)`, `send_file(path)`, `write("tail", Coalesced)` are queued together. The peer must receive head + file + tail in this order. Writes of a stream keep their order even if a file is in the middle.

#### Test `empty_file_finishes`
An empty file: the callback is called once with count 0.

#### Test `short_file_reports_what_it_sent`
File of 5 bytes, ask for 100: the callback gives 5 (not an error), and `pending_bytes()` is 0.

#### Test `missing_file_throws`
`send_file` of a path that does not exist throws `std::system_error` right away with code `ENOENT` (not through the callback).

#### Test `broken_connection_fails_the_file`
The client closes first (plus a 10 ms sleep), then `send_file` of 8 MB: the callback gets an error exactly once, and `pending_bytes()` is 0.

#### Test `closing_cancels_a_file`
32 MB file, the peer never reads (it only fills the socket buffer). The stream is destroyed after the loop was asked to stop by a tick. Then `shutdown(client, SHUT_RDWR)` and `run` again: the callback must have been called once with an error. The comment says a blocked splice must end too.

## Settings, constants and limits

| Name | Value | Meaning |
|---|---|---|
| `kPort` (hello_http, multithread_http) | 8080 | HTTP port of the examples. Both use the same port, so run only one. |
| `kPort` (udp_echo) | 9000 | UDP echo port |
| `kPort` (udp_sockperf) | 9001 | sockperf port |
| `kEntries` | 256 (HTTP), 1024 (UDP) | io_uring ring size per loop |
| `kBufferCount` / `kBufferSize` | 1024 / 2048 (echo), 1024 / 512 (sockperf) | receive buffer ring of the UDP examples |
| `kMaxWorkers` | 16 | upper limit of UDP worker threads |
| worker count | 16 fixed (multithread_http), `clamp(hardware_concurrency/2, 1, 16)` (UDP) | threads |
| `kCpu` | 0 | CPU of the hello_http loop |
| `kHeaderSize` / `kFlagsOffset` | 14 / 9 | sockperf packet size minimum and flags byte |
| `kClientFlag` / `kPongFlag` | 0x01 / 0x02 | sockperf flag bits |
| `TIMEOUT` of each test | 120 s | ctest timeout (`tsunagi_add_test`) |
| `RUN_SERIAL` | TRUE | ctest never runs two tests together (locked memory limit) |
| `kFdRetries` / `kFdRetryUs` (support/test.cpp) | 100 / 1000 us | waiting for the kernel to close ring FDs after a test |
| `kRetries` / `kRetryUs` (support/loop.cpp) | 300 / 10000 us | `open_loop` retries when ENOMEM |
| `kMaxCheckedFd` (support/net.cpp) | 4096 | `open_fds` looks at FD numbers below this |
| `kWriteSmallSize` / `Medium` / `Large` | 4 KB / 64 KB / 1 MB | write pool size classes (from `include/tsunagi/core/options.hpp`) |
| `kTinyPool` | 2 small, 1 medium, 1 large, overflow limit 8192 | pool of write_pool_test |
| `kRegisteredPool` | 8 small, 2 medium, 0 large, registered buffers | pool for the zero copy fixed tests |

## Things that bite

- `ulimit -l` (locked memory) is shared by rings and zero copy sends of the same user. That is why every test runs alone (`RUN_SERIAL`). If other programs of the user hold it, `Loop` throws ENOMEM. Tests that use `open_loop` retry and then skip; tests that build `Loop` directly would fail. Do not remove `RUN_SERIAL`.
- Every test is checked for leaked file descriptors: after the test, `open_fds()` must come back to the old count within 100 ms (`fds_are_back`). A test that leaks an fd makes the whole executable abort, not just that test. Always `::close(pair.client)` at the end of a socket test.
- `open_fds` counts only fds below 4096.
- The first failed `TSUNAGI_CHECK` aborts the executable. Later tests of that file do not run.
- Tests run in source order. Some tests assume a clean state; do not share globals between tests.
- Timer tests use real time (10 to 60 ms windows). On a very loaded machine `every_keeps_its_period` (upper bound 260 ms) and `catch_up_mode_runs_missed_ones` (upper bound 95 ms) can be flaky.
- `hugetlb_mode_uses_huge_pages` and `hugetlb_mode_fails_above_the_pool` depend on the machine (huge page pool). They skip or accept ENOMEM/EINVAL instead of failing.
- `a_loop_can_go_once_its_post_ran` is a race test; it only fails by crash or sanitizer, so run it with ASan/TSan sometimes.
- A test thread that calls `loop.wait()` from a foreign thread is expected to get an exception: a `Loop` belongs to one thread (`other_thread_is_rejected`). `post` is the only thread-safe entry.
- Examples: the HTTP examples never limit request size, never parse bodies; they are demos. `multithread_http` pins worker N to CPU N and asks for huge pages, so it can fail on small machines (caught and printed per worker).
- The two HTTP examples use the same port 8080.
- Destroying a `Timer`, `Stream` or `File` cancels its pending work. Data passed to `File::write` by reference (like in `a_dropped_file_stops_its_calls_safely`) must stay alive until the callback, or until the object is destroyed (the destructor waits for the cancel).

## How to change it

1. Add a new test to an existing file: at the end of the file write `TSUNAGI_TEST(my_name) { ... }`. Use `Loop loop(kSmallLoop)` (or `open_loop` if the test needs a lot of locked memory), `socket_pair()` for TCP, `TSUNAGI_CHECK` for checks. No other registration is needed. Run only it with `./loop_test my_name`.
2. Add a new test file: create `Tsunagi/tests/<folder>/<name>_test.cpp` that includes `"tsunagi/tsunagi.hpp"`, `"support/test.hpp"` (and `support/net.hpp` or `support/loop.hpp` if needed), then add one line `tsunagi_add_test(<name>_test <folder>/<name>_test.cpp)` to `Tsunagi/tests/CMakeLists.txt`. The file does not need its own `main`: `support/test.cpp` has it.
3. Add a new helper used by several tests: declare it in `support/net.hpp` (or `support/loop.hpp`), define it in the matching `.cpp`; both are already in `tsunagi_test_support`. A helper used by one file only goes into that file's anonymous namespace.
4. Add a new example: make `Tsunagi/examples/<name>/CMakeLists.txt` like the existing ones (`find_package(Threads REQUIRED)` if you use threads, `add_executable`, `target_link_libraries(... tsunagi ...)`, `-Wall -Wextra`) and add `add_subdirectory(examples/<name>)` in `Tsunagi/CMakeLists.txt` next to the others, inside the "only when not a subproject" block.
5. Test a new option of `LoopOptions` or a new `HugePageMode`/`SubmitMode`/`WriteMode`: follow the existing patterns. For a mode that may not exist on every kernel, catch `std::system_error`, check the error code is one you expect, and call `tsunagi::test::skip(reason)` like `hugetlb_mode_uses_huge_pages` does.
