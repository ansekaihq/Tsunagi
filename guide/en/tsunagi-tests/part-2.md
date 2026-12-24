# tsunagi-tests — part 2: network tests (listener, modes, socket, stream, udp) and the loop test helper

## What this part is

Ansekai is a game backend. Tsunagi is the network engine under it. It is built on Linux `io_uring` (a kernel feature where you queue I/O jobs in a ring and the kernel finishes them in the background). The engine lives in `Tsunagi/include` and `Tsunagi/src`. The folder `Tsunagi/tests` holds its tests.

This part covers five test files in `Tsunagi/tests/net/` and one helper file in `Tsunagi/tests/support/`:

- `listener_test.cpp` tests the TCP `Listener` (accepts new connections).
- `modes_test.cpp` runs the same traffic under every combination of engine options ("modes").
- `socket_test.cpp` tests `Address`, moving and closing sockets, ports, bind addresses.
- `stream_test.cpp` tests the TCP `Stream` (one connection: receive, write, shutdown, limits, pause).
- `udp_test.cpp` tests the `UdpSocket`.
- `support/loop.cpp` is the helper `open_loop`, which creates a `Loop` and retries if the kernel has no locked memory free.

Vocabulary used below:
- **Loop** = `tsunagi::Loop`, the object that owns the io_uring ring and runs callbacks. `loop.run()` runs until nothing is left to wait for.
- **Callback only**: all async calls take a function that is called later with a result. Results are `std::expected`-like values (`has_value()`, `*x`, `.error()`), here named `AcceptResult`, `RecvResult`, `WriteResult`, `SendResult`.
- **Buffer ring** = a pool of receive buffers the kernel fills. `loop.buffers().available()` says how many are free. Tests check that it is back to `buffer_count` at the end, which proves no buffer leaked.
- **FD** = file descriptor, the integer the OS gives for a file or socket.

Every test file is one executable. The harness (`support/test.cpp`, other part) runs each `TSUNAGI_TEST` function, and after each test checks that the count of open FDs is the same as before. So every test must close everything it opens.

## How it works from start to finish

```
CMakeLists.txt: tsunagi_add_test(name, file)  -> one executable per file, linked with tsunagi_test_support
   |
main() in support/test.cpp  -> runs every TSUNAGI_TEST (or only the ones whose name contains argv[1])
   |
 each test:  Loop loop(options)  -> create a listener / socket pair / udp socket
             -> arm a callback (on_accept / on_recv / write / send_to)
             -> loop.run()  (callbacks fire, the test code checks values with TSUNAGI_CHECK)
             -> check counters, loop.buffers().available(), close raw FDs
   |
 main(): fds_are_back(before) -> retries ~100 times for 1 ms, then aborts if FDs leaked
```

Typical pattern: the test makes a plain OS client socket (`connect_to`, `socket_pair`, or `::socket`) on one side and a Tsunagi object on the other. The plain side is used on purpose, so the test does not depend on Tsunagi to judge Tsunagi. Big data goes through helper threads (`write_all` and `read_all` run in `std::thread`) because the loop thread must stay free.

`TSUNAGI_CHECK(cond)` prints file, line and the condition then calls `std::abort()`. It also works in release builds (unlike `assert`). So one failed check kills the whole test binary.

## Files

### `Tsunagi/tests/net/listener_test.cpp` — tests for `tsunagi::net::tcp::Listener`

Run by the CMake target `listener_test`. It checks accept in both modes (`AcceptMode::Multishot` = one armed accept gives many callbacks; `AcceptMode::Single` = one callback per arm, you re-arm yourself), lifetime rules, running out of FDs, keep-alive and nodelay options, backlog, and IPv6.

File-local helpers, in an anonymous namespace:

#### `kSmallLoop`
`LoopOptions{.entries = 64, .buffer_count = 16, .buffer_size = 2048}`. A small loop used by almost all tests. `entries` is the ring size.

#### `kIgnore`
A callback that does nothing with an `AcceptResult`. Used when the test only needs to arm an accept.

#### `kNever`
A callback that fails the test (`TSUNAGI_CHECK(false)`) if called. Used to prove a callback is NOT called, for example after the listener is destroyed.

#### `error_of(Function)`
Template helper. Runs the function, and if it throws `std::system_error` returns `error.code().value()` (an `errno` value). Returns 0 if nothing was thrown. Used to assert "this call must throw with EALREADY" and similar.

#### `multishot_accepts_all`
Makes a listener on port 0 (the kernel picks a free port), connects 50 plain clients, arms `on_accept`, closes the listener after the 50th accept. Checks each `AcceptResult` has a value and `stream->loop() == &loop`. At the end every client must read 0 bytes (end of stream), because streams that nobody keeps are closed when the callback returns. Proves multishot accepts everything and that dropped streams close.

#### `accepted_streams_have_no_delay`
Reads `TCP_NODELAY` with `getsockopt` on the accepted stream and expects 1. So the engine turns Nagle off (no waiting to merge small packets) by default on accepted sockets.

#### `single_fires_once`
In `AcceptMode::Single` with two waiting clients, the first `on_accept` fires once (`accepted == 1`), `loop.run()` returns, then a second `on_accept` gets the second client (`accepted == 2`). Shows one arm = one accept.

#### `single_can_rearm_from_its_callback`
A recursive callback (`AcceptCallback callback`) calls `listener.on_accept(callback)` again inside itself until 5 clients are accepted. Proves re-arm inside the callback is legal.

#### `close_in_single_callback`
Closes the listener inside its own accept callback. After `loop.run()`, `listener.fd() == kInvalidFd`.

#### `wrong_on_accept_calls_fail`
Second `on_accept` while armed throws `EALREADY`. `on_accept` after `close()` throws `EBADF`. Then `loop.run()` is called so the cancelled accept can finish.

#### `listener_can_move_while_accepting`
Arms accept, then moves the `Listener` into a `std::optional<Listener>`. The callback closes `moved`. Proves the pending operation follows the object when it is moved (the internal state is not tied to the old address).

#### `destroyed_listener_ends_run`
Listener with an armed accept goes out of scope. The next `loop.run()` must return (the accept is cancelled) and `kNever` must not be called.

#### `loop_can_die_with_a_retired_accept`
Arms accept, closes the listener, and lets the `Loop` be destroyed without running it. Must not crash or leak (the loop destructor has to clean up an accept that is "retired", meaning cancelled but not yet finished).

#### `connection_of_a_cancelled_accept_is_closed`
A client connects after `on_accept` was armed and the listener is destroyed right after. Then `loop.run()`. If the kernel had already accepted a connection into the cancelled operation, the engine must close that FD. The FD-count check in `main` would catch a leak.

#### `move_assign_stops_the_old_accept`
`first.on_accept(kNever); first = std::move(second);` The move assignment must cancel the old accept and close the old FD. Then `first.close()` and `loop.run()`.

#### `out_of_fds_recovers_by_itself`
Lowers `RLIMIT_NOFILE` to 4096, fills all FDs with `dup(0)`, and arms accept. The callbacks get an error `EMFILE`. The test checks that calling `on_accept` inside the error callback throws `EALREADY` (the listener is still armed and is retrying by itself). After the second error it frees the FDs and restores the limit. The listener must then deliver the waiting client (`accepted == 1`). Expectation: `errors == 2`. Side effect: changes a process limit, restored at the end. (unclear: how long the engine waits between retries, this is in `src`, not in this file.)

#### `closing_in_a_retry_stops_it`
Same FD exhaustion setup, but the callback closes the listener on the first error. Expectation: exactly one error, the retry loop stops. Limits and FDs are restored after `loop.run()`.

#### `keep_alive_mode_reaches_the_stream`
Listener options `keep_alive_mode = On, keep_alive_idle = 42, keep_alive_interval = 7, keep_alive_count = 3`. The accepted stream must show `SO_KEEPALIVE == 1`, `TCP_KEEPIDLE == 42`, `TCP_KEEPINTVL == 7`, `TCP_KEEPCNT == 3`. Local lambda `option(fd, level, name)` reads one socket option.

#### `keep_alive_is_off_by_default`
Default options give `SO_KEEPALIVE == 0` on accepted streams.

#### `backlog_limits_waiting_connections`
Listener with `backlog = 1`, never armed. Two clients connect (kernel takes backlog + 1). A third non-blocking `connect` gives `EINPROGRESS` and `poll(POLLOUT, 100 ms)` returns 0, so it stays waiting. Checks the backlog option reaches `listen()`. Timing-based (100 ms), but it asserts a negative so a slow machine does not cause a false failure.

#### `ipv6_listener_accepts_ipv6`
`ip_mode = IpMode::V6`, client uses `connect_to_v6`. One accept expected.

#### `ipv6_only_refuses_ipv4`
V6 listener: an IPv4 connect gets `ECONNREFUSED`. So V6 mode means IPv6 only (`IPV6_V6ONLY`).

#### `dual_listener_accepts_both`
`IpMode::Dual`: both an IPv4 and an IPv6 client are accepted (2 accepts).

#### `many_listeners_work_together`
Three listeners in one loop, each with its own client and callback (`on_accept([&, index]...)`). `listeners.reserve(3)` is needed so the vector does not reallocate (the callbacks capture `index` and use `listeners[index]`). Expect 3 accepts.

### `Tsunagi/tests/net/modes_test.cpp` — every engine option combination

Runs the same scenarios under all option combinations. A mode is an enum in `LoopOptions`: `FileMode` (Normal / Fixed = io_uring "direct descriptors"), `BufferMode` (Fixed / Incremental buffers), `SubmitMode` (Normal / Sqpoll = a kernel thread polls the submit queue), `NapiMode` (Off / BusyPoll = kernel busy polls the network card queue), `registered_buffers` (bool), and `WriteMode` per write (Normal, Zctx = zero copy send, ZctxFixed, Coalesced = several writes merged into one `sendmsg`). Using `open_loop` here, so the tests wait if the user's locked memory limit is full instead of failing.

All helpers sit in an anonymous namespace.

#### `echo(const LoopOptions&, WriteMode)`
Opens a loop, a listener and a client. Two threads: `writer` sends 2 MiB (`random_bytes(2 << 20, 7)`) then `shutdown(SHUT_WR)`; `reader` reads back the same size. In the loop, accepted stream receives chunks and writes each one back with the given mode, counting `received` and `written`. After the peer's end of stream (empty chunk) the stream closes once `written == received`. Checks `result == data` and `loop.buffers().available() == options.buffer_count`. Chunks are moved into `write` (`std::move(*chunk)`), so the receive buffer is held until the write finishes and returned after.

#### `lifecycle(const LoopOptions&)`
Two blocks.
1. Multishot: 30 clients; each stream is kept in `std::vector<std::unique_ptr<Stream>>`. Each client writes "x" and closes. When a stream gets end of stream its `unique_ptr` is reset, which destroys it inside its own callback. After `run`, all pointers are null and all buffers are back.
2. Single accept mode, re-arming once to get two streams. Then a 16 MiB `random_bytes(1 << 24)` write is queued on `streams[0]` and all streams are cleared. The write callback must be called with an error (`cancelled == 1`), proving destroying a stream cancels its queued writes and still calls the callback.

#### `small_pieces(const LoopOptions&)`
A thread writes 64 KiB in 37-byte pieces (sleeps 100 us now and then) and closes. The receiver keeps `Buffer` objects in `held` until more than 3 are held, then concatenates and clears them. Shows holding receive buffers for a while does not lose data or stall. Result must equal the data and all buffers return.

#### `packets(const LoopOptions&)`
UDP: 200 packets "packet0" ... sent with `send_to`, even indexes `WriteMode::Normal`, odd `WriteMode::Zctx`. When `buffer_mode == Incremental` the receive uses `RecvMode::Single` and re-arms in the callback, because (comment in code) multishot cannot run on incremental buffers. Else `RecvMode::Multishot`. Checks 200 sends finished, 200 packets arrived in order, buffers all back. (Order on loopback is what the test expects; the test does not say UDP promises it.)

#### `file_and_shutdown(const LoopOptions&)`
Writes 2 MiB to a temp file (`mkstemp` in `/tmp/tsunagi_test_XXXXXX`), starts a 1 ms repeating `Timer` that counts ticks (proving the loop stays alive), then on accept: `write("head")`, `send_file(file, 0, size)`, `shutdown(callback)`. In the shutdown callback the stream closes and the timer stops. A reader thread must get `"head" + data` exactly, so order is write, file, then the end of writes. File is closed and unlinked at the end. `ticks` is counted but not checked.

#### `run_all(LoopOptions)`
Runs `echo` for `Normal`, `Zctx`, `ZctxFixed`, `Coalesced`, then `lifecycle`, `small_pieces`, `packets`, `file_and_shutdown`.

#### `every_mode_combination_works`
The only registered test. Five nested loops: `FileMode` {Normal, Fixed} x `BufferMode` {Fixed, Incremental} x `SubmitMode` {Normal, Sqpoll} x `NapiMode` {Off, BusyPoll} x `registered_buffers` {false, true} = 32 combinations, each with `run_all`. Base options: `entries 256, buffer_count 64, buffer_size 4096, fixed_files 4096, write_small_count 16, write_medium_count 2, write_large_count 0`. Slow and heavy; CMake gives it the 120 s timeout. If the machine lacks a feature (for example Sqpoll), the `Loop` constructor may throw (unclear: that is decided in `src`).

### `Tsunagi/tests/net/socket_test.cpp` — `Address`, moves, closing, ports and bind addresses

Static checks at file top (compile time):
- `Listener` is not copyable.
- `Listener` is nothrow move constructible.
- `Stream` and `UdpSocket` are nothrow move assignable.

Local helpers: `kSmallLoop` (same as listener file), `is_open(int fd)` (true when `fcntl(fd, F_GETFD)` works, so the FD is still alive), and `error_of`.

#### `address_parses_and_prints`
`Address("192.168.1.7", 9000)`: `ip()` returns the text, `port()` 9000. A bad text `"not an ip"` throws `EINVAL`.

#### `address_works_with_ipv6`
`Address("2001:db8::1", 9000)`: `v6()` true, `size()` equals `sizeof(sockaddr_in6)`; for IPv4 `size()` equals `sizeof(sockaddr_in)` and `v6()` false.

#### `move_gives_the_fd`
After `Listener moved = std::move(listener)` the new object has the FD and the old shows `kInvalidFd`.

#### `self_move_keeps_the_fd`
`listener = std::move(same)` (same object) must not close the FD.

#### `move_assign_closes_the_old_fd`
Two `UdpSocket`s. `first = std::move(second)` closes first's old FD (`!is_open(old_fd)`), and first has second's FD.

#### `close_is_safe_twice`
Calling `close()` two times is fine, FD becomes `kInvalidFd` and is really closed.

#### `set_fd_replaces_the_old_fd`
`Stream stream(loop, pair.server)` wraps an existing FD. `set_fd(other)` closes the old one and takes the new one. Calling `set_fd(other)` with the same FD again must not close it.

#### `protocols_are_right`
`proto()` is `Protocol::Tcp` for `Listener` and `Stream`, `Protocol::Udp` for `UdpSocket`.

#### `busy_ports_fail`
Listening or binding on a port that is already used (without shared mode) throws `EADDRINUSE`, for TCP and UDP.

#### `shared_port_can_be_used_twice`
`PortMode::Shared` (`SO_REUSEPORT`): two listeners on one port work. A third listener without shared mode throws `EADDRINUSE`.

#### `shared_udp_port_can_be_used_twice`
Same as above, for UDP.

#### `shared_udp_port_gets_packets_on_every_socket`
Two UDP sockets on a shared port, each counting packets. 200 packets are sent from 200 different new sockets (`send_packet(port, "x")` with no fd makes a new socket each time). The kernel picks a socket by the sender address hash, so both must get some (`first_count > 0`, `second_count > 0`). Both close when the total reaches 200. (This is statistical: a very unlucky hash could fail it.)

#### `listen_on_a_chosen_address`
`Listener::listen(loop, "127.0.0.2", 0)`. `getsockname` shows that address. Connecting to `127.0.0.1` on that port gets `ECONNREFUSED`, so only the chosen address listens.

#### `listen_on_ipv6_loopback_accepts`
`Listener::listen(loop, "::1", 0)` accepts an IPv6 client.

#### `wrong_addresses_fail`
Text that is not an IP gives `EINVAL`. `192.0.2.1` (a documentation address not on this machine) gives `EADDRNOTAVAIL` for both `Listener::listen` and `UdpSocket::bind`.

#### `udp_binds_a_chosen_address`
`UdpSocket::bind(loop, "127.0.0.2", 0)` receives a packet sent with `send_to` to that address.

### `Tsunagi/tests/net/stream_test.cpp` — tests for `tsunagi::net::tcp::Stream`

The biggest file. A `Stream` is one TCP connection bound to a loop. It has `on_recv`, `write`, `shutdown`, `close`, `pause_recv` / `resume_recv`, `on_drain`, `set_write_limits`, `pending_bytes`, `writable`, `recv_paused`. Most tests build the pair with `socket_pair()` (two plain connected sockets: `client` stays with the test, `server` is given to a `Stream`) so no listener is needed.

Local constants: `kSmallLoop` (16 buffers x 1024), `kTinyRing` (only 4 buffers x 1024, to force the ring to run dry), `kBigLoop` (256 entries, 64 buffers x 4096). `error_of` as before.

#### `echo(WriteMode, size)` (helper)
Like the one in modes_test, but on a socket pair. Reads, writes back with the given mode, closes after peer end and all written. Checks data is equal and `kBigLoop.buffer_count` buffers are back.

#### `recv_gets_data_and_end`
Client writes "hello" and closes. The callback gets "hello", then one empty chunk (end of stream, `ends == 1`). Buffers all back. Rule shown here: an empty successful `RecvResult` means the peer closed.

#### `echo_keeps_data_in_normal_mode`, `echo_keeps_data_in_zctx_mode`, `echo_keeps_data_in_coalesced_mode`
Each calls `echo(mode, 5 << 20)` (5 MiB) in the named write mode.

#### `writes_keep_their_order`
20 chunks of 1 MiB (alternating `Normal` and `Zctx`). Callback of each checks the count equals the size and records the index; the final order must be 0..19 and the data equal. Writes take a `std::string_view`-like input without copying here (the strings stay alive in a `std::deque`, which does not move its elements).

#### `one_write_can_be_more_than_four_gigabytes`
One `write` of a `BigBuffer` (4.06 GiB). The peer reads with `MSG_TRUNC`, which drops the bytes in the kernel, and only counts. The callback and the peer must both see the whole length.

#### `coalesced_writes_mix_with_normal_writes`
300 writes of sizes 100000 / 0 / 5000 bytes (by `index % 3`), every 7th `Normal`, others `Coalesced`. Covers: more writes than one `sendmsg` can carry, empty writes, and writes bigger than the socket buffer. Completion order must be 0..299, data equal.

#### `broken_pipe_fails_the_queue_without_signal`
Client closed first, then 6 x 1 MiB writes in `Normal` and `Zctx`. Some write must fail (`errors > 0`) and every callback is called (`errors + successes == 6`). The test process must not die from `SIGPIPE` (that is what "without signal" means; the engine must send with `MSG_NOSIGNAL` or similar; (unclear: exact mechanism is in `src`)).

#### `reset_is_delivered_as_error`
Client sets `SO_LINGER {1, 0}` then closes, which sends a TCP reset. The receive callback gets an error with `ECONNRESET`.

#### `single_recv_fires_once`
`on_recv(cb, RecvMode::Single)` gets "abc" once, count 1, and `run` returns.

#### `single_recv_can_rearm_from_its_callback`
The callback re-arms itself once (and the client writes "z" meanwhile). Count 2.

#### `wrong_calls_fail`
Second `on_recv` while armed throws `EALREADY`. After `close()`, `on_recv` and `write("x")` throw `EBADF`. `loop.run()` then finishes the cancel.

#### `hoarded_buffers_park_the_recv`
With `kTinyRing` (4 buffers) the callback keeps each chunk in `held`. When 4 are held, the ring is empty, and the engine parks the receive (waits until a buffer comes back). `loop.next_tick(drain)` copies them out and frees them, and receiving continues. Writer thread sends 64 KiB and closes. At the end the result equals the data and all 4 buffers are back.

#### `parked_stream_can_be_closed`
Stream parked because the ring is empty (4 buffers held, 16 KiB sent) is destroyed while the user still holds the buffers. After `held.clear()` and `run`, all 4 buffers are back and nothing crashes.

#### `many_streams_share_a_tiny_ring`
32 streams, 4 buffers of only 256 bytes in the loop, each peer sent 8192 bytes and closed. Each stream resets itself on end of stream. Expect all 32 closed, every stream's data right, 4 buffers back. Proves streams waiting for a buffer all get served.

#### `stream_can_die_in_its_recv_callback`
`stream.reset()` inside `on_recv`. Must be safe.

#### `stream_can_die_in_its_write_callback`
First write's callback destroys the stream. The second queued write's callback must be called with `ECANCELED` (`cancelled == 1`).

#### `close_cancels_writes_after_the_kernel_leaves`
Three 16 MiB writes (`Normal` and `Zctx`), `next_tick` stops the loop, then the stream is destroyed at the end of the scope, and a second `loop.run()` lets it finish. All 3 callbacks must be called (`called == 3`) and all buffers back. "After the kernel leaves" = the sends were already submitted to the kernel when closed. The receive callback must never run (`TSUNAGI_CHECK(false)`).

#### `close_cancels_zero_copy_writes_on_a_direct_descriptor`
Same with `FileMode::Fixed` (direct descriptors; the socket has no normal FD so `setsockopt` cannot be used on it; code comment says the ring resets it right before closing). Uses a real `Listener` to get the stream. In `next_tick` the stream is reset and the loop stopped; two `run` calls. 3 callbacks, buffers back.

#### `loop_can_die_with_a_retired_write`
A zero copy 16 MiB write plus a normal one are queued, then the stream is destroyed and the loop stopped, and the `Loop` is destroyed with the retired operations still pending. The write is given `{}` as callback (empty callback is allowed). Must not crash.

#### `stream_can_move_while_working`
The `Stream` is moved into `std::optional` while `on_recv` is armed. The callback uses `moved`. Count 1 chunk, then closes at the end of stream.

#### `shutdown_comes_after_all_writes`
Writes 4 MiB then `shutdown(callback)` (the half-close of the sending side). The peer reads until the end and expects `data.size() + 1` bytes asked but exactly `data` received: no lost byte, and the end is not early. Callback `status.has_value()`, `finished == 1`. For `Normal` and `Zctx`.

#### `shutdown_keeps_receiving`
After `shutdown`, the peer sees end of stream (`read` returns 0) but can still send; the stream receives "still open". So shutdown only closes the sending side.

#### `write_after_shutdown_fails`
`write("late")` after `shutdown()` gets an error `EPIPE`.

#### `stream_can_close_in_shutdown_callback`
Destroying the stream inside its shutdown callback is safe; `on_recv` callback never runs.

#### `pending_bytes_follow_the_queue`
`pending_bytes()` is 0, after two 1 MiB writes it is `2 * blob.size()`, and 0 again after the reader drains and loop runs. It counts bytes queued but not yet finished.

#### `full_queue_drains_once_at_low_limit`
`set_write_limits(3 << 20, 1 << 20)` (high = 3 MiB, low = 1 MiB). `on_drain` callback is registered. Three 1 MiB writes keep `writable()` true. The fourth makes `writable()` false (queue passed the high limit). A fifth is still accepted. After the peer reads, `on_drain` fires exactly once, and in it `writable()` is true and `pending_bytes() <= 1 MiB`. So: backpressure, `writable()` turns false above high limit and drain fires when it goes down to the low limit.

#### `failed_queue_is_not_counted`
Peer closed first. With limits (1 MiB, 512 KiB) two 1 MiB writes make `writable()` false. After the loop, the writes failed and `pending_bytes() == 0` and `writable()` true again. Failed writes must be taken out of the count.

#### `zero_copy_falls_back_when_locked_memory_runs_out`
Sets `RLIMIT_MEMLOCK` to 1024 after the ring exists. A 4 MiB `Zctx` write must still finish with the full count (falls back to normal copy send when locking pages fails). Limit restored. Data equals.

#### `paused_recv_leaves_bytes_in_the_kernel`
After 64 KiB received, `pause_recv()`; a timer after 200 ms checks `recv_paused()`, that not all data arrived, and calls `resume_recv()`. While paused, only results already on their way are allowed (the check allows up to `buffer_count * buffer_size` extra bytes). 8 MiB total, writer thread blocks when the kernel buffer is full. Result equals data, buffers back, `resumed` true. Shows pause = TCP backpressure to the sender.

#### `resume_before_the_cancel_lands_loses_nothing`
In every chunk it calls `pause_recv()` then `resume_recv()` right away. Pause cancels the kernel receive; the cancel result arrives later. The test proves resume before that cancel arrives does not lose data and does not report an error (`errors == 0`). 256 KiB.

#### `parked_recv_can_pause_and_resume`
Ring runs dry (parked), then in `next_tick` the test pauses (takes the stream out of the queue of buffer waiters), copies the held buffers, checks `recv_paused()`, and resumes. 32 KiB, `kTinyRing`.

#### `paused_stream_can_be_closed`
After one chunk the stream pauses. `loop.run()` returns because a paused receive is not pending in the kernel. `recv_paused()` is true. Then the stream is destroyed, `run` again, buffers back.

### `Tsunagi/tests/net/udp_test.cpp` — tests for `tsunagi::net::udp::UdpSocket`

A `UdpSocket` receives datagrams: `RecvResult` holds a `Datagram` with `data` (a `Buffer`), `from` (an `Address`) and `truncated` (true if the packet was bigger than the buffer). It sends with `send_to(data, address, callback, WriteMode)`. Like `Stream`, it has `set_write_limits`, `on_drain`, `pending_bytes`, `writable`.

Local constants: `kSmallLoop` (16 x 2048), `kShortBuffers` (16 x 256), `kTinyRing` (4 x 512). Helpers: `error_of`, and `local(int fd)` which builds `Address("127.0.0.1", port_of(fd))`.

#### `multishot_gets_packets_and_senders`
A client socket bound on loopback sends 10 packets. Each callback checks the text `packet<i>` (so order is kept), `from.ip() == "127.0.0.1"`, `from.port() == port_of(client)` and `truncated == false`. Closes after 10. Buffers back.

#### `empty_packet_is_not_an_error`
A zero-byte datagram arrives as a success with `data.empty()`.

#### `binary_payload_is_kept`
`"a\0b\0c"` (5 bytes with zero bytes inside) arrives unchanged.

#### `big_packets_are_truncated`
A 1000-byte packet into 256-byte buffers, in both `RecvMode::Multishot` and `Single`: `truncated` true and `data.size() <= buffer_size`.

#### `single_recv_gets_the_sender`
`RecvMode::Single` with re-arm inside the callback. Gets "one" then "two" in order with a non-zero sender port.

#### `sends_arrive_in_order`
50 `send_to` calls (`Normal` then `Zctx`). All callbacks succeed (`sent == 50`) and the packets arrive in order. The strings are held in a `std::deque` so they stay alive until sent.

#### `received_buffer_can_be_sent_back`
The server sends `std::move(packet->data)` straight back to `packet->from` (zero copy reuse of the receive buffer), with callback `{}`. The client must get "ping". Buffers all back at the end.

#### `failed_send_does_not_stop_the_next`
A 70000-byte datagram is too big for UDP: callback gets `EMSGSIZE`. The next small send still succeeds.

#### `wrong_calls_fail`
Second `on_recv` throws `EALREADY`. After `close()`, `on_recv` and `send_to` throw `EBADF`.

#### `hoarded_buffers_park_the_recv`
4-buffer ring, 12 packets sent, the callback keeps every `Datagram` (`held`). Only 4 arrive at first (`held.size() == 4`). Then the test loops: copy texts, clear `held` (frees buffers), `loop.run()`, until nothing is held. All 12 must arrive in order. The socket was asked to close after the 12th callback.

#### `parked_socket_can_be_closed`
Ring of 2 buffers, 4 packets, the socket is destroyed while 2 datagrams are held. After `held.clear()` and `run`, 2 buffers back.

#### `close_finishes_send_callbacks`
Two `send_to` to port 9 (discard), then the socket is destroyed before `run`. Both callbacks are called; the second gets `ECANCELED` (the first may succeed or fail: the test does not check it).

#### `destroyed_socket_ends_run`
Socket with an armed receive and a queued send is destroyed. `run` returns, receive callback is never called, buffers back.

#### `socket_can_die_in_its_callback`
`socket.reset()` inside `on_recv` is safe (socket kept in `std::unique_ptr<UdpSocket>`).

#### `socket_can_move_while_receiving`
Moved into `std::optional` after arming; the callback closes `moved`. Count 1.

#### `an_error_doesnt_end_a_multishot_recv`
A packet goes to a port where nobody listens, and the kernel gives the socket `ECONNREFUSED` with its next recv. The callback gets the error once, then somebody does listen there and sends a packet: the same `on_recv` hears it. A timer ends the test after 5 seconds if nothing comes.

#### `incremental_buffers_need_single_recv`
With `BufferMode::Incremental`, plain `on_recv` (multishot default) throws `ENOTSUP`. Only `RecvMode::Single` is allowed there. This matches what `modes_test::packets` does.

#### `ipv6_packets_go_both_ways`
Two V6 sockets; server checks `from.v6()` and `from.ip() == "::1"` and echoes `std::move(packet->data)`. In both receive modes.

#### `dual_socket_answers_ipv4`
Dual socket gets an IPv4 packet; the sender address shows as the IPv4-mapped form `"::ffff:127.0.0.1"` and the answer still reaches the IPv4 client.

#### `pending_bytes_follow_the_sends`
`set_write_limits(2500, 500)`, `on_drain` counter. Two 1000-byte sends: `pending_bytes() == 2000`, `writable()` true. The third makes it 3000, `writable()` false. After `run`: `pending_bytes() == 0`, exactly one drain.

### `Tsunagi/tests/support/loop.cpp` — `open_loop`, a Loop with retry

Implements the function declared in `support/loop.hpp`. Used by `modes_test.cpp` (and possibly by other test files in other parts; grep shows `modes_test.cpp` in this part). The reason it exists: the kernel frees the locked memory of an old ring a bit after the ring was closed. With 32 combinations in a row, a new `Loop` can fail with `ENOMEM` for a short time.

#### `kRetries`
`300`.

#### `kRetryUs`
`10000` (10 ms). Together: up to about 3 seconds of waiting.

#### `tsunagi::test::open_loop(const LoopOptions &options)`
Returns `std::unique_ptr<Loop>`. Tries `std::make_unique<tsunagi::Loop>(options)` up to `kRetries` times. If it throws `std::system_error`, it checks the error is `ENOMEM` (any other error aborts the test via `TSUNAGI_CHECK`) and sleeps `kRetryUs`. If every try fails, it calls `tsunagi::test::skip("ulimit -l stays full")`, which throws `Skipped` and the harness prints `skip <name>: ...` and goes on. A skipped test is not a failure. Side effect: creating a ring takes locked memory from the user's `ulimit -l`.

## Settings, constants and limits

| Name | Value | Meaning |
|---|---|---|
| `kSmallLoop` (listener, socket, udp, stream) | entries 64, 16 buffers; 2048 bytes (listener/socket/udp) or 1024 bytes (stream) | default test loop |
| `kTinyRing` (stream) | 64 entries, 4 buffers x 1024 | makes the buffer ring run dry |
| `kTinyRing` (udp) | 64 entries, 4 buffers x 512 | same for UDP |
| `kShortBuffers` (udp) | 16 buffers x 256 | forces truncation |
| `kBigLoop` (stream) | 256 entries, 64 buffers x 4096 | bulk traffic tests |
| modes_test base options | entries 256, 64 x 4096, fixed_files 4096, write_small 16, write_medium 2, write_large 0 | for the 32-combination run |
| `kRetries` / `kRetryUs` (loop.cpp) | 300 / 10000 us | `open_loop` retry |
| `RLIMIT_NOFILE` in FD tests | 4096 | lowered to fill all FDs |
| `RLIMIT_MEMLOCK` in the zero-copy fallback test | 1024 | small so locking send pages fails |
| TCP keep-alive in test | idle 42, interval 7, count 3 | checked in the stream options |
| write limits in tests | (3 MiB, 1 MiB), (1 MiB, 512 KiB), (2500, 500) | high and low water marks |
| CMake test timeout | 120 s, `RUN_SERIAL` | per executable |

## Things that bite

- `TSUNAGI_CHECK` aborts the whole executable at the first failure. Failing tests do not continue.
- The harness checks the FD count after every test. A test that leaks one FD fails, even if all checks passed. Close raw FDs (`pair.client`, `client`, files).
- Tests must run one at a time (`RUN_SERIAL`): rings and zero copy sends share the user's `ulimit -l`.
- After you destroy or `close()` a Tsunagi object, call `loop.run()` once more so cancelled operations finish; otherwise callbacks and buffers are still pending. Several tests end with such a `run`.
- Buffer counts: always check `loop.buffers().available() == buffer_count` at the end of tests that receive. Datagrams/`Buffer`s held by the test must be cleared first.
- `std::deque<std::string>` (not `std::vector`) is used where a write keeps a view of the string; a vector could move elements.
- In `many_listeners_work_together`, `listeners.reserve(3)` is required, because callbacks index into the vector.
- Tests that change `setrlimit` must restore it, also on the paths that checked fine; if a check aborts, the process ends anyway.
- Incremental buffer mode cannot use multishot receive (`ENOTSUP`). Code written for all modes (as in `modes_test.cpp`) must pick `RecvMode::Single` and re-arm.
- Timing-based checks exist (`usleep(10000)` after closing a peer, a 100 ms poll, a 200 ms timer). They are written so slow machines do not give a false failure, but a very loaded machine may be flaky. `shared_udp_port_gets_packets_on_every_socket` depends on kernel hashing.
- `echo` in `stream_test.cpp` and in `modes_test.cpp` are two different functions with the same name in different files.
- A test name appears twice across files (`wrong_calls_fail`, `hoarded_buffers_park_the_recv`); they are separate executables, so this is fine, but the name filter `argv[1]` is per executable.

## How to change it

1. **Add a new test for an existing class.** Open the file for that class (`stream_test.cpp` for `Stream`, `udp_test.cpp` for `UdpSocket`, `listener_test.cpp` for `Listener`, `socket_test.cpp` for address/move/close). Add `TSUNAGI_TEST(my_new_behavior) { ... }` at the end. Make a `Loop loop(kSmallLoop);`, use `socket_pair()` or `Listener::listen(loop, 0)`, arm callbacks, call `loop.run()`, check results, and close every raw FD. No registration step is needed: the macro registers the test before `main`.
2. **Add a new test executable.** Create `Tsunagi/tests/<folder>/name_test.cpp` and add `tsunagi_add_test(name_test <folder>/name_test.cpp)` in `Tsunagi/tests/CMakeLists.txt`. It links `tsunagi_test_support` (harness, net helpers, `open_loop`) automatically.
3. **Add a new engine option to the mode matrix.** If `LoopOptions` gets a new enum, add one more nested `for` in `every_mode_combination_works` and set it in the `run_all({...})` initializer in `modes_test.cpp`. Remember the combinations multiply (now 32).
4. **Add a new write mode.** Add it to the list in `run_all` (`echo` runs for each mode), and add a `echo_keeps_data_in_<mode>_mode` test and an order test like `writes_keep_their_order` in `stream_test.cpp`. For UDP add it to the loops in `sends_arrive_in_order` and `received_buffer_can_be_sent_back` in `udp_test.cpp`.
5. **Change the retry for locked memory.** Edit `kRetries` and `kRetryUs` in `Tsunagi/tests/support/loop.cpp`. Use `open_loop` instead of `Loop loop(...)` in tests that create many loops in one process.
