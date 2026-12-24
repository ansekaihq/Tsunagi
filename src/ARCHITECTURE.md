# Architecture of tsunagi-core

Tsunagi is the `io_uring` network and file engine of Ansekai (Ansekai is the game backend platform; HTTP, rooms, plugins and game logic live there, not here). This module is the library itself: `include/tsunagi/` (public headers), `src/` (sources) and `CMakeLists.txt`. Per-function entries are in [part-1](../guide/en/tsunagi-core/part-1.md) and [part-2](../guide/en/tsunagi-core/part-2.md); the index is the [README](../guide/en/tsunagi-core/README.md). Turkish version: [ARCHITECTURE.tr.md](ARCHITECTURE.tr.md). The tests have their own file: [tests/ARCHITECTURE.md](../tests/ARCHITECTURE.md).

Words: an **SQE** is a request put in the kernel's submission ring. A **CQE** is the answer from the completion ring. A **Loop** is one thread with one ring. An **Operation** is one job that waits for the kernel.

## 1. The parts and how they talk

```
 user code (same thread as its Loop)
   |
   |  tcp::Listener   tcp::Stream     udp::UdpSocket    fs::File / fs::remove...   Timer
   |  (accept)        (recv, write,   (recv, send_to)   (read, write, sync)        (after, every)
   |                   send_file)
   |      |               |                 |                 |                      |
   |  AcceptOperation  RecvOperation   RecvOperation     FileOperation          TimerOperation
   |                   WriteOperation  SendOperation
   |      \______________|_________________|_________________|______________________/
   |                                  Operation (arm, stop, complete)
   |                                  BufferOperation (recv side: parking)
   |                                  Completion (base: complete(res, flags))
   v                                        |
  Loop  ---- get_sqe / cancel / close_fd / close_fixed / retire / release ---->  io_uring ring
   |-- BufferRing  (provided receive buffers)  <- PageMemory (mmap, huge pages)
   |-- WritePool   (outgoing memory slots)     <- PageMemory
   |-- Waker + eventfd  (wake-up for post())
   `-- ticks (next_ticks_), retired_ map, pending_ counter
```

- `Loop` does not know sockets. Sockets know the Loop. A socket class (`Stream`, `Listener`, `UdpSocket`) owns an FD and creates its operations lazily.
- Every kernel job is an `Operation`. The SQE's `user_data` is the address of the Completion, so `Loop::reap` can call `complete` on it.
- `WriteBudget` is a small counter inside `WriteOperation` (TCP) and `SendOperation` (UDP).
- Receive data is a `Buffer` (RAII, goes back to `BufferRing` when destroyed). Send data is a `WriteBuffer` (RAII, goes back to `WritePool`) or the caller's own memory.
- Public umbrella header: `tsunagi/tsunagi.hpp`. Build: static library `tsunagi`, every `src/*.cpp` is compiled (glob), links `liburing` PUBLIC, C++23 PUBLIC.

## 2. Main data flows

### 2.1 Start up of a Loop

```
Loop::Loop(options)
  sched_setaffinity (if cpu >= 0)
  ring flags: SINGLE_ISSUER | SUBMIT_ALL | CQSIZE (CQ = 4 x SQ)
              Sqpoll -> SQPOLL + idle 1000 ms        else DEFER_TASKRUN | TASKRUN_FLAG
  io_uring_queue_init_params
  try { register ring fd; (Fixed files) register sparse files; (BusyPoll) register napi;
        BufferRing; WritePool; (registered_buffers) register 2 regions (0 = receive, 1 = write);
        eventfd; waker.arm() }
  catch { free in order: eventfd, write pool, buffers, ring; rethrow }
```

### 2.2 Accept, receive, answer (TCP)

```
Listener::listen -> socket, options, bind, listen          (throws std::system_error)
listener.on_accept(cb) -> AcceptOperation.arm()  --SQE-->  kernel
 kernel accepts -> CQE -> Loop::reap -> Completion::complete -> AcceptOperation::finish
    -> Stream(loop, fd or direct slot) -> cb(Stream)
stream.on_recv(cb2) -> RecvOperation.arm()                 (multishot, buffer group)
 bytes arrive -> kernel picks a buffer from BufferRing -> CQE (buffer id in flags)
    -> RecvOperation::finish -> BufferRing::take -> cb2(Buffer)
 user destroys Buffer -> BufferRing::release -> provide(id) back to the kernel
                         + resume() one parked operation if any
stream.write(Buffer | WriteBuffer | string_view, cb, mode)
    -> WriteOperation::enqueue: push_back, budget.add, arm() if idle
    -> prepare(): SQE for the FRONT item only (order kept)
    -> finish() -> advance(): pop done items, budget.remove, re-arm, call callbacks, then drain callback
```

### 2.3 Stopping something

```
~Stream / close() / ~Timer ...
  Operation::stop(std::unique_ptr<Operation>)
     mark cancelled -> Loop::cancel (SQE: cancel)  -> Loop::retire (retired_[address] = object)
  kernel sends the last CQE (often -ECANCELED)
  Operation::complete -> discard(res, flags)   (give back the buffer, close what must be closed)
                      -> Loop::release         (object freed)
FD is closed through the ring (Loop::close_fd / close_fixed) so it is closed after earlier queued work.
```

### 2.4 post() from another thread

```
other thread:  post(fn): lock posted_mutex_; posted_.push_back(fn); write(eventfd, 1); unlock
loop thread:   Waker CQE (read of the eventfd) -> Waker::complete: lock, move posted_ to next_ticks_, unlock, arm again
               next wait(): run_ticks() runs fn
```

### 2.5 One iteration of run()

```
run(): while (running_ && (has_work() || !next_ticks_.empty())) wait()
wait(): run_ticks()  (only ticks queued before this call)
        wait_nr = 1 only if no ticks, has work, not stopping
        io_uring_submit_and_wait(wait_nr)   (EINTR, EAGAIN, EBUSY are ignored, others throw)
        reap(): for each CQE: cqe_seen first; pending_-- unless F_MORE; complete(res, flags)
has_work() = pending_ > 1   (the Waker is always one pending SQE)
```

## 3. State and where it lives

- Everything is in memory. There is no database, no config file, no file Tsunagi writes by itself (it only does the file work the caller asks for through `fs::File`).
- Per Loop: `options_`, the ring, `pending_`, `next_ticks_`, `retired_` (kept-alive operations), `buffers_` (BufferRing, default 256 buffers of 4 KiB), `write_pool_` (4 KiB x 256, 64 KiB x 32, 1 MiB x 4 by default), `wake_fd_`, `posted_` with `posted_mutex_`.
- Per Stream: the FD (or a direct slot), at most one `RecvOperation`, at most one `WriteOperation` (created on the first write), the write budget.
- Per UdpSocket: one `RecvOperation`, one `SendOperation`, the budget. Per File: a `State` object that holds the pending `FileOperation`s.
- Kernel state that matters: locked memory (`ulimit -l`, used when `registered_buffers` is on), open FDs, huge page pool (`HugePageMode`), `net.core.somaxconn` (caps the backlog).
- Memory that must stay alive until the callback: the `string_view` you pass to `write`, `send_to`, `File::read`, `File::write(string_view)`.

## 4. Threads and locks

- One Loop = one thread. Objects made from a Loop (Stream, Listener, UdpSocket, Timer, File) are used only on that thread. No locks.
- The only mutex is `Loop::posted_mutex_`. It protects `posted_`. `post` holds it while it also writes the eventfd, on purpose: after the unlock the loop may run the function and a waiter may destroy the Loop, so `post` must not touch the Loop after unlocking.
- `Loop::stop` is not thread safe; from another thread use `post([&]{ loop.stop(); })`.
- `IORING_SETUP_SINGLE_ISSUER` means only the creating thread may submit to the ring. This is why a Loop is bound to its creator thread.
- Many cores: run one Loop per thread. `PortMode::Shared` (`SO_REUSEPORT`) lets every Loop listen on the same port. A connection stays on its Loop.
- A `File` may be used by two Loops (test `two_loops_share_one_file`). (unclear: the exact rule for which thread may call what on a shared File; read `src/fs/file.cpp` before relying on it.)
- A callback may destroy the object that is calling it (stream, socket, timer, file). So `advance`, `advance_file`, `fail` and `deliver` finish their bookkeeping first, call the callback, and touch nothing after it.

## 5. How it fails and recovers

| Situation | What happens |
|---|---|
| `io_uring` cannot start, bad option, not enough locked memory | `Loop::Loop` throws `std::system_error`; the catch block frees in order and rethrows. |
| `Listener::listen`, `UdpSocket::bind`, wrong calls (`on_recv` twice, write on a closed stream, multishot UDP with `BufferMode::Incremental`) | Throw `std::system_error` (for example `EALREADY`, `ENOTSUP`). |
| A later job fails (peer reset, `EPIPE`, bad file) | The callback gets an error result. |
| TCP write error | `fail()` rejects the whole queue (stream order cannot continue). UDP errors are per packet; the next send still runs. |
| SQ is full | `get_sqe` submits to make room; in `Sqpoll` it waits with `io_uring_sqring_wait`; otherwise it throws `EBUSY`. |
| Out of descriptors on accept (`EMFILE`, `ENFILE`, `ENOBUFS`, `ENOMEM`) | `AcceptOperation` waits `kRetryDelay` (100 ms) and tries again by itself. |
| UDP recv error in multishot mode | The callback gets the error, `RecvOperation` arms again after `kRetryDelay` (100 ms). Packets that came meanwhile wait in the socket. |
| No free receive buffer | The recv operation parks (`BufferOperation::wait_for_buffer`) and resumes when a `Buffer` is destroyed. |
| Write pool and heap overflow limit (64 MiB default) both full | `Loop::allocate` returns `std::nullopt`. |
| Callback throws | The exception leaves `Loop::wait()` and so `run()` (`reap` has no catch in the code described). The CQE was already marked seen, so it is not dispatched twice. |
| Object destroyed while the kernel holds a request | It is stopped: cancel, retire, last CQE, discard, release. |
| Loop destroyed with retired operations | The destructor submits queued closes, clears `retired_`, frees pool, buffers, ring in that order. |
| Close during a zero copy send | The FD is closed with RST on purpose (`SO_LINGER {1, 0}` via `close_fixed(reset)`), because the socket still holds the pages. |
| `buffer_count` not a power of two | (unclear: no check in this code; the kernel ring rule says it must be.) |

## 6. Security boundaries

- Tsunagi has no authentication, no TLS and no parsing. It moves raw bytes. Everything above that (TLS, HTTP, protocol parsing, limits per user) is Ansekai's job.
- What it trusts: the kernel. `Address(const sockaddr*, socklen_t)` does not check the family. Data of a `Buffer` is whatever the peer sent; the code does not look at it.
- What it checks: lengths and ownership of its own memory. `WriteBuffer::append` refuses data that does not fit. `contains` checks whether a view lies in the pool or the ring. UDP reports `truncated` when a packet is bigger than a buffer.
- Resource limits against a bad peer: the write budget (`writable()`, `on_drain`, default 1 MiB high and 256 KiB low) lets the caller stop writing to a slow peer; `pause_recv` leaves bytes in the kernel so TCP slows the sender; the pool's overflow limit stops unlimited memory growth; the listen `backlog` (default 4096) limits waiting connections.
- Not limited by Tsunagi: how many streams exist, how large one received buffer may be held, how long a peer may stay silent. Keep-alive exists but is off unless `KeepAliveMode::On`.
- FD safety: an FD is closed through the ring after earlier operations, so a reused number is never hit by an old queued operation.
- `send_file(path)` reads the size once at the start.

## 7. Performance limits

| Knob | Default | Note |
|---|---|---|
| `entries` | 4096 | SQ size; CQ is 4 times larger because multishot makes more CQEs |
| `buffer_count` x `buffer_size` | 256 x 4 KiB | receive buffers per Loop; a held `Buffer` uses one slot |
| write pool | 256 x 4 KiB, 32 x 64 KiB, 4 x 1 MiB | heap fallback up to `write_overflow_limit` 64 MiB |
| `fixed_files` | 65536 | direct descriptor table, only with `FileMode::Fixed` |
| `busy_poll_us` | 50 | only with `NapiMode::BusyPoll` |
| `kMaxCoalesced` | 64 | writes in one coalesced `sendmsg` |
| `kPipeSize` | 1 MiB | step size of `send_file` |
| `kMaxStep` | 0x7ffff000 bytes | most bytes of one read, write or send; a longer call takes several steps |
| write budget | 1 MiB high / 256 KiB low | |
| huge page size | 2 MiB | sizes round up to it |

- `Sqpoll` keeps a kernel thread and a CPU busy; it cannot be combined with `DEFER_TASKRUN`.
- `registered_buffers` pins memory; both regions count against `ulimit -l`. Without it `ZctxFixed` cannot use fixed sends.
- One Loop is one thread. More throughput means more Loops.

## 8. How it is tested

Tests are in `Tsunagi/tests/` (see [tests/ARCHITECTURE.md](../tests/ARCHITECTURE.md)). They run one at a time (`RUN_SERIAL`) because rings share `ulimit -l`.

| Area | Test file |
|---|---|
| Loop: run, ticks, dispatch, stop, `post`, thread rule, pinning, SQPOLL | `tests/core/loop_test.cpp` |
| Buffer ring, huge page modes, incremental buffers | `tests/core/buffer_test.cpp` |
| Timer | `tests/core/timer_test.cpp` |
| WritePool, WriteBuffer | `tests/core/write_pool_test.cpp` |
| Address, Socket, ports, bind addresses | `tests/net/socket_test.cpp` |
| Listener, accept, backlog, keep-alive, IPv6 | `tests/net/listener_test.cpp` |
| Stream: receive, write order, zero copy, coalesce, shutdown, limits, pause | `tests/net/stream_test.cpp` |
| `send_file` | `tests/net/file_test.cpp` |
| UDP | `tests/net/udp_test.cpp` |
| 32 combinations of engine options | `tests/net/modes_test.cpp` |
| `fs::File` and path calls | `tests/fs/fs_test.cpp` |

Run `ctest` in the build folder, or one executable with a name filter. The CMake option `TSUNAGI_SANITIZE` builds with ASan and UBSan; use it for the race and lifetime tests.

## 9. How to add or change

1. **New loop option.** Add the field (and default constant) to `LoopOptions` in `core/options.hpp`. Read it in `Loop::Loop`. If setup can fail, put it inside the try block and free it in both the catch block and `Loop::~Loop`, in the same order. Add a case to `tests/net/modes_test.cpp` if it changes traffic behavior.
2. **New kind of operation.** Derive from `detail::Operation` (or `BufferOperation` for provided-buffer receive). Implement `prepare`, `finish`, `discard`. Call `arm()`. Use `CallbackOperation<YourOp, Result>` to get a callback. Stop it with `Operation::stop` from the owner's destructor. A new `.cpp` needs no CMake edit; re-run CMake.
3. **New timer behavior.** Add a value to `TimerMode` and handle it in `TimerOperation::finish`.
4. **New write size class.** Add the constants to `options.hpp`, the count to `LoopOptions`, then `region_size` and the `classes_` and `counts` lists in the `WritePool` constructor. Keep them small to large.
5. **New file call.** Add a `Kind` and a case in `FileOperation::prepare`, decode in `FileOperation::finish`, add a public function like `tsunagi::fs::remove` using `start_path`, declare it in `fs/file.hpp`.
6. **New write mode.** Add it to `WriteMode` in `net/socket.hpp`; add the case in `WriteOperation::prepare` and `SendOperation::prepare`; check `zero_copy_in_flight` and both `finish` functions.
7. **New listener or UDP option.** Add the field to `ListenOptions` or `BindOptions` and a `set_option` line in `Listener::open` or `UdpSocket::open`.
8. **New TCP queue item kind.** Extend `Kind` and `PendingWrite`, add a wrapper like `shutdown`, a case in `prepare`, handling in `finish` and `advance`; make `fail` and the destructor free what it owns.
9. **Thread-safe entry point.** Do not add locks. Call `post` with a function that does the work on the loop thread.
10. Add a test, and add a line under Unreleased in `CHANGELOG.md` of the touched repo (project rule). Do not bump versions without asking.
