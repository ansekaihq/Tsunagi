# tsunagi-core — part 1: build file, all public headers, and the core sources

## What this part is

Tsunagi is the network engine of the Ansekai project (Ansekai is the game backend; it has a main server, nodes, rooms, plugins and so on, but all of that lives in other repos/modules). Tsunagi itself knows nothing about games. It is a C++23 static library built on Linux `io_uring`. `io_uring` is a Linux kernel feature: you put requests (SQEs, "submission queue entries") into one queue, the kernel does the work, and it puts the answers (CQEs, "completion queue entries") into another queue. Tsunagi wraps this so a user can do TCP, UDP and file work with callbacks.

This part contains: the `CMakeLists.txt` that builds the library, every public header under `include/tsunagi/` (core, fs, net, tcp, udp, and the umbrella `tsunagi.hpp`), and the `.cpp` files of the `core` folder except `write_pool.cpp` (that file is not in this part; its class `WritePool` is declared in `write_pool.hpp`, which is described here). The `.cpp` files of `src/fs`, `src/net`, `src/net/tcp`, `src/net/udp` are also not in this part, so for the fs/net headers this guide describes only what the header declares and promises. Where behavior depends on those `.cpp` files it says "(unclear: ...)".

The heart is `Loop`: one thread owns one `Loop`, and the Loop owns one `io_uring` ring. Everything else (sockets, timers, files) creates "operations" that put SQEs into the ring of a Loop and get called back when the CQE comes.

## How it works from start to finish

```
user code (thread T)
   |  Loop loop(options)         -> io_uring_queue_init_params, BufferRing, WritePool, eventfd + Waker
   |  Stream/Listener/UdpSocket/Timer/File  create an Operation subclass
   |  operation.arm()            -> Loop::get_sqe(this)  (the SQE's user_data = the operation's address)
   |                                prepare(sqe) fills it
   |  loop.run()                 -> while (has_work or ticks): wait()
   |        wait(): run_ticks(); io_uring_submit_and_wait(); reap()
   |        reap(): for each CQE -> Completion::complete(res, flags)
   |                  Operation::complete -> finish(res, flags)  (or discard() if stopped)
   |                       finish decodes the result -> deliver(result) -> user callback
   v
other threads: loop.post(fn)  -> push into posted_, write eventfd -> Waker CQE -> fn moves to next_ticks_
```

Receiving data: the kernel picks a free buffer from the `BufferRing` ("provided buffers") when bytes arrive; the CQE says which buffer (id in the flags). `BufferRing::take` wraps it in a `Buffer` object. When the user destroys the `Buffer`, `BufferRing::release` gives the memory back to the kernel (`provide`) and wakes one parked operation if any was waiting for a free buffer.

Sending data: the user gets memory from `Loop::allocate` (a `WriteBuffer` from `WritePool`) or passes their own bytes, and the write operation sends from there without copying. `WriteBudget` counts queued bytes so the user can slow down for a slow peer.

Stopping an operation: `Operation::stop` marks it cancelled, asks the kernel to cancel (`Loop::cancel`) and hands the object to the loop (`Loop::retire`). The kernel still sends a last CQE for it; `Operation::complete` then calls `discard` (give back buffers) and `Loop::release` frees the object. This is why the kernel never touches freed memory.

## Files

### `Tsunagi/CMakeLists.txt` — builds the library `tsunagi`

CMake 3.25 or newer. Project `tsunagi`, language CXX.

#### `CMAKE_EXPORT_COMPILE_COMMANDS ON`
Writes `compile_commands.json` for editors and tools.

#### `pkg_check_modules(URING REQUIRED IMPORTED_TARGET liburing)`
Finds `liburing` through pkg-config; the build fails if it is missing. The target `PkgConfig::URING` is linked PUBLIC, so every user of tsunagi also links liburing.

#### option `TSUNAGI_SANITIZE` (default OFF)
When ON, adds `-fsanitize=address,undefined -fno-omit-frame-pointer` to compile and link options (for test runs).

#### `TSUNAGI_SOURCES`
`file(GLOB_RECURSE ... CONFIGURE_DEPENDS src/*.cpp)`: every `.cpp` under `src/` is compiled, so a new source file needs no CMake edit.

#### target `tsunagi` (STATIC library)
- `cxx_std_23` is PUBLIC: users must compile with C++23 too (the headers use `std::expected`).
- `include` is a PUBLIC include directory (so `#include "tsunagi/..."` works for users).
- `-Wall -Wextra` is PRIVATE (only for building the library).

#### LTO block
Only if `PROJECT_IS_TOP_LEVEL` (tsunagi built on its own, not as a sub-project): checks `check_ipo_supported` and turns on interprocedural optimization for Release builds. The comment explains why a parent project decides this itself: its linker cannot read LTO objects otherwise.

#### examples and tests block
Only when top level: adds `examples/hello_http`, `examples/multithread_http`, `examples/udp_echo`, `examples/udp_sockperf`, calls `enable_testing()` and adds `tests`. As a sub-project none of these build.

### `Tsunagi/include/tsunagi/tsunagi.hpp` — umbrella header

Only `#include`s: buffer, buffer_ring, loop, operation, options, timer, write_budget, write_pool, fs/file, net/address, net/options, net/socket, net/tcp, net/udp. A user can include just this. It does not include `callback_operation.hpp`, `completion.hpp`, `buffer_operation.hpp` or `page_memory.hpp` directly (some arrive through other headers).

### `Tsunagi/include/tsunagi/net/tcp.hpp` and `net/udp.hpp` — small umbrella headers

`tcp.hpp` includes `tcp/listener.hpp` and `tcp/stream.hpp`. `udp.hpp` includes `udp/udp_socket.hpp`.

### `Tsunagi/include/tsunagi/core/options.hpp` — all tuning knobs of a Loop

Only constants, enums and the `LoopOptions` struct. See the table at the end for values.

#### `kDefaultBufferCount`, `kDefaultBufferSize`
How many receive buffers the loop gives to the kernel (256) and the size of each (4 KiB). The count must be a power of two (a rule of io_uring buffer rings).

#### `kWriteSmallSize`, `kWriteMediumSize`, `kWriteLargeSize`
Slot sizes of the write pool: 4 KiB, 64 KiB, 1 MiB.

#### `kDefaultWriteSmallCount`, `kDefaultWriteMediumCount`, `kDefaultWriteLargeCount`
How many slots of each size: 256, 32, 4.

#### `kDefaultWriteOverflowLimit`
When the pool slots are all in use, the heap can give up to this many bytes (64 MiB). After that `allocate` returns nothing.

#### `enum class HugePageMode { Auto, Hugetlb, Off }`
How `PageMemory` asks for memory. Auto: reserved huge pages if available, else transparent huge pages. Hugetlb: reserved huge pages only, throws if the reserved-page `mmap` fails (for example the pool is empty). Off: normal pages.

#### `enum class BufferMode { Fixed, Incremental }`
Fixed: each recv uses a whole buffer. Incremental: several recvs share one buffer until it is full (small messages waste less memory).

#### `kDefaultEntries`, `kDefaultFixedFiles`, `kDefaultBusyPollUs`
SQ size 4096; table of direct descriptors 65536; NAPI busy poll 50 microseconds.

#### `enum class FileMode { Normal, Fixed }`
Normal: streams use normal file descriptors. Fixed: streams live in a table inside the ring ("direct descriptors"); then `fd()` of a stream is an index into the ring table, not a real FD.

#### `enum class SubmitMode { Normal, Sqpoll }`
Normal: `run()` submits with a system call. Sqpoll: a kernel thread reads the SQ so system calls go away, but it burns a CPU.

#### `enum class NapiMode { Off, BusyPoll }`
BusyPoll: poll the network card while waiting; lower latency but uses a CPU.

#### `struct LoopOptions`
Fields (with defaults): `entries`, `buffer_count`, `buffer_size`, `fixed_files`, `busy_poll_us`, `write_small_count`, `write_medium_count`, `write_large_count`, `write_overflow_limit`, `cpu` (-1 means do not pin the thread), `registered_buffers` (false; needed for `WriteMode::ZctxFixed`; both pools count against `ulimit -l`), `huge_page_mode` (Auto), `buffer_mode` (Fixed), `file_mode` (Normal), `submit_mode` (Normal), `napi_mode` (Off). Read by `Loop`, `BufferRing`, `WritePool`. Tiny example: `LoopOptions o; o.cpu = 2; o.buffer_size = 16*1024; Loop loop(o);`.

### `Tsunagi/include/tsunagi/core/completion.hpp` — base of everything that waits for a CQE

#### `class detail::Completion`
Abstract. Its address is put in the SQE as `user_data`; when the CQE arrives the loop casts `user_data` back and calls `complete(res, flags)`. Multishot operations get `complete` more than once. Has a virtual destructor. Subclasses: `Operation`, `Loop::Waker`, `Loop::Ignorer`.

### `Tsunagi/include/tsunagi/core/operation.hpp` and `src/core/operation.cpp` — base of all socket/file/timer operations

`Operation` is a `Completion` that knows its loop, its fd, whether the fd is a direct descriptor, and two flags: `armed_` (it is in the kernel) and `cancelled_` (its owner gave up). Subclasses implement `prepare` (fill the SQE), `finish` (decode a CQE) and `discard` (free what a CQE of a stopped operation carries). It does not know how results reach the user, so a callback API is only one choice (see `CallbackOperation`); the architecture stays ready for coroutines.

#### `kMaxStep` (0x7ffff000)
The most bytes of one SQE. Linux moves no more than this in one read, write or send, and an SQE has only 32 bits for a length. `FileOperation` and `WriteOperation` cut a longer call into steps of this size.

#### `Operation::Operation(Loop &loop, int fd, bool fixed = false)`
Stores the loop pointer, fd, fixed flag; `armed_` and `cancelled_` start false.

#### `static void Operation::stop(std::unique_ptr<Operation> operation)`
Gives up an operation. If it is null or not armed, nothing happens (the unique_ptr is just destroyed, freeing it). If armed: sets `cancelled_`, calls `Loop::cancel` and `Loop::retire`, so the loop keeps the object alive until its last CQE. Called by `Timer::stop`, `Listener`, `Stream`, `UdpSocket`, `File` (grep: timer.cpp, listener.cpp, stream.cpp, udp_socket.cpp, file.cpp). Edge: a non-armed operation is freed at once.

#### `void Operation::arm()`
Gets an SQE (`Loop::get_sqe(this)`, which may throw), lets `prepare` fill it, adds `IOSQE_FIXED_FILE` if `uses_fixed_file()` is true, then sets `armed_ = true`. Note `armed_` is set after `prepare`.

#### `bool Operation::armed() const`
Is the operation in the kernel.

#### `virtual bool Operation::active() const`
Will it deliver more results. Base: same as `armed_`. Subclasses extend (parked recv, paused recv, retrying accept) because they can be waiting for something outside the kernel.

#### `virtual bool Operation::uses_fixed_file() const`
Base returns `fixed_`. `WriteOperation` overrides it because one step can target something else (files go through a pipe).

#### `void Operation::complete(int res, uint32_t flags)`
Called by the loop for each CQE. If `IORING_CQE_F_MORE` is not set, the kernel will send no more CQEs, so `armed_ = false`. If not cancelled, calls `finish`. If cancelled: calls `discard`, and when no more CQEs are coming (`!armed_`) calls `Loop::release(this)`, which deletes this object. After `release` nothing of the object may be touched (the code returns right after).

#### `Loop &Operation::loop() const`, `int Operation::fd() const`
Protected getters.

#### protected pure virtuals `prepare`, `finish`, `discard`
`finish` comment: the object can be destroyed during the call if `armed()` is false (the user callback may delete the owner).

### `Tsunagi/include/tsunagi/core/callback_operation.hpp` — turns an operation's results into a callback

#### `template <Base, Result> class detail::CallbackOperation : public Base`
The constructor takes a `std::function<void(Result)>` and forwards the other args to `Base`. Used by `stream.cpp`, `udp_socket.cpp`, `listener.cpp`. (The timer has its own twin, `CallbackTimer` in timer.cpp.)

#### `void deliver(Result result) override`
If `armed()` the operation is still in the kernel, so no one can destroy it from the callback and it calls `callback_` directly. If not armed, the owner might destroy this object inside the callback, so it must not run the callback from the member that dies. It makes a local `callback`: if `active()` (will deliver more) it copies `callback_`, else it moves it out. Then calls the local one. Trap: if the callback destroys the object, nothing member-related may be used after the call (the code does not).

### `Tsunagi/include/tsunagi/core/loop.hpp` and `src/core/loop.cpp` — the event loop

A `Loop` belongs to the thread that created it; only `post()` is safe from other threads. It cannot be copied or moved (the kernel keeps the ring address; completions point to the loop). Private members: `options_`, `ring_`, `running_`, `stopping_`, `pending_` (operations that will still produce at least one CQE), `next_ticks_`, `retired_` (map of kept-alive completions), `ignorer_`, `buffers_`, `write_pool_`, `wake_fd_`, `posted_mutex_`, `posted_`, `waker_`.

#### Constants in loop.cpp
`kCqMultiplier` = 4 (the CQ is 4 times the SQ because multishot makes more CQEs than SQEs), `kSqThreadIdle` = 1000 ms (SQPOLL thread sleep time), `kRegisteredRegions` = 2, `kReceiveRegion` = 0, `kWriteRegion` = 1 (indexes of the two registered memory regions).

#### `Loop::Loop(const LoopOptions &options)`
Throws `std::system_error` on any failure. Steps in order:
1. If `cpu >= 0`: `sched_setaffinity` on the current thread, so ring memory is allocated near that CPU.
2. Ring params: `IORING_SETUP_SINGLE_ISSUER | SUBMIT_ALL | CQSIZE`, `cq_entries = entries * 4`. In `Sqpoll` mode adds `IORING_SETUP_SQPOLL` and `sq_thread_idle`; otherwise adds `DEFER_TASKRUN | TASKRUN_FLAG` (the comment says these cannot be used together with the kernel thread).
3. `io_uring_queue_init_params`.
4. Inside a try block (because the destructor does not run if a constructor throws): `io_uring_register_ring_fd` (optimization only, result ignored); if `FileMode::Fixed`, `io_uring_register_files_sparse` with `fixed_files` slots; if `NapiMode::BusyPoll`, `io_uring_register_napi` with `busy_poll_us`; creates `BufferRing` and `WritePool`; if `registered_buffers`, registers two regions (receive buffers, write pool) with `io_uring_register_buffers`; creates a blocking `eventfd` (`EFD_CLOEXEC`) as `wake_fd_`; calls `waker_.arm()`.
5. The catch block closes the eventfd if open, resets pool and buffers, `io_uring_queue_exit`, and rethrows.

Because the Waker is armed, `pending_` is 1 right after construction.

#### `Loop::~Loop()`
`io_uring_submit` first (queued closes must run so an FD closed through the ring does not stay open), clears `retired_` (retired operations may hold buffers), unregisters buffers if registered, resets write pool and buffers, `io_uring_queue_exit`, closes `wake_fd_`. Order matters: buffers are freed only after everything that holds them.

#### `Loop::Ignorer::complete(int, uint32_t)`
Does nothing. It is the target for SQEs nobody waits for (cancels, closes).

#### `Loop::Waker` (`Waker(Loop&)`, `arm()`, `complete`)
`arm()` queues a read of 8 bytes from the eventfd into `value_`. `complete` locks `posted_mutex_`, moves every posted function to `next_ticks_`, clears `posted_`, unlocks, and arms again. This is how another thread wakes a sleeping loop.

#### `void Loop::run()`
Sets `running_ = true`, `stopping_ = false`, then loops `while (running_ && (has_work() || !next_ticks_.empty())) wait();`. At the end both flags are false. So `run()` returns when `stop()` was called or when nothing is left.

#### `void Loop::stop()`
`stopping_ = running_; running_ = false;`. Takes effect after the current iteration; `stopping_` makes `wait()` not block. If `run()` is not running, `stopping_` stays false (so a stray stop does nothing later). Not thread safe: from another thread use `post([&]{ loop.stop(); })`.

#### `void Loop::next_tick(std::function<void()> fn)`
Queue a function for the next iteration. Same thread only. Not counted by `has_work()`, but `run()` also checks `next_ticks_`.

#### `void Loop::post(std::function<void()> fn)`
The only thread-safe call. Locks the mutex, pushes the function to `posted_`, writes 1 to the eventfd, all while holding the lock (the comment: the loop might run the function as soon as the lock is free, and whoever waited may destroy the loop right after; so nothing of the loop is touched after unlocking). The write result is ignored on purpose. It wakes a sleeping loop but does not keep `run()` alive (the Waker is not counted in `has_work`).

#### `bool Loop::has_work() const` (private)
`pending_ > 1`: something other than the Waker is in the kernel.

#### `const LoopOptions &Loop::options() const`, `detail::BufferRing &Loop::buffers()`
Getters. Used by operations, buffer code.

#### `std::optional<WriteBuffer> Loop::allocate(std::size_t size)`
Forwards to `WritePool::allocate`. Returns empty when pool and overflow are both full (usually peers are too slow).

#### `const WriteStats &Loop::write_stats() const`
Counters of the pool.

#### `int Loop::fixed_index(std::string_view data) const`
Returns -1 if `registered_buffers` is off; 0 if the data lies in the receive buffer ring; 1 if it lies in the write pool; else -1. Used by `write_operation.cpp` and `send_operation.cpp` to choose `ZctxFixed` sends.

#### `io_uring_sqe *Loop::get_sqe(Completion *completion)`
Gets a free SQE. If the queue is full: `io_uring_submit` to make room (throws on error), tries again; in Sqpoll mode loops with `io_uring_sqring_wait` until there is room; otherwise throws `EBUSY`. Sets `user_data` to the completion and increments `pending_`. Note `pending_` is increased here, even if the caller never submits.

#### `void Loop::cancel(Completion *completion)`
Queues `io_uring_prep_cancel` for that completion, reporting to `ignorer_`. The cancelled operation still gets its own final CQE (usually with `-ECANCELED`).

#### `void Loop::close_fixed(int index, bool reset = false)`
Closes a direct descriptor through the ring. If `reset`: first an SQE that sets `SO_LINGER {1, 0}` (so the close sends RST and drops unsent data), flagged `IOSQE_FIXED_FILE | IOSQE_IO_HARDLINK` (hard link: the close runs even if the setsockopt fails on an old kernel). Then `io_uring_prep_close_direct`. Callers: `accept_operation.cpp`, `stream.cpp`.

#### `void Loop::close_fd(int fd)`
Queues `io_uring_prep_close` so the close runs after the operations queued before it. Closing at once would let the number go to a new socket while an old queued operation still names it. Callers: `udp_socket.cpp`, `stream.cpp`.

#### `void Loop::retire(std::unique_ptr<Completion>)` / `void Loop::release(Completion *)`
`retire` stores the object in `retired_` keyed by its address; `release` erases it (destroying it). Used by `Operation::stop`, `Operation::complete`, and `file.cpp`.

#### `void Loop::wait()`
One iteration: `run_ticks()`; compute `wait_nr` = 1 only if there are no ticks, there is work and not stopping (otherwise 0 so it does not block); `io_uring_submit_and_wait`; errors other than `EINTR`, `EAGAIN`, `EBUSY` throw; then `reap()`.

#### `void Loop::run_ticks()` (private)
Takes the count of ticks queued now and runs exactly that many; ticks queued by those ticks wait for the next iteration.

#### `void Loop::reap()` (private)
For each CQE: read `user_data`, `res`, `flags`; call `io_uring_cqe_seen` BEFORE the dispatch (so an exception cannot dispatch the same CQE twice); if `IORING_CQE_F_MORE` is not set, `pending_--`; then `completion->complete(res, flags)`. Trap: `complete` may destroy the completion, never use it after.

### `Tsunagi/include/tsunagi/core/page_memory.hpp` and `src/core/page_memory.cpp` — memory from mmap

#### `constexpr kHugePageSize` (cpp)
2 MiB.

#### `PageMemory::PageMemory(std::size_t size, HugePageMode mode)`
Rounds `size` up to whole 2 MiB pages. If mode is not Off, tries `mmap` with `MAP_HUGETLB | MAP_HUGE_2MB`. If that fails: with `Hugetlb` throws `std::system_error` ("mmap hugetlb"); otherwise plain anonymous `mmap` (throws "mmap" on failure) followed by `madvise` with `MADV_HUGEPAGE` (Auto) or `MADV_NOHUGEPAGE` (Off). The comment: the reserved pool is empty by default, transparent huge pages need no pool. `huge_pages_` tells whether the reserved kind worked.

#### `PageMemory::~PageMemory()`
`munmap`. Not copyable or movable (the kernel may keep the address).

#### `data()`, `size()`, `huge_pages()`
Getters. `size()` is the rounded size.

### `Tsunagi/include/tsunagi/core/buffer.hpp` and `src/core/buffer.cpp` — received bytes

A `Buffer` is a view of received bytes inside the BufferRing memory. While it lives, that memory is not given back to the kernel. Destroying it returns it. Move only.

#### `Buffer::Buffer()`
Empty (null ring).

#### `Buffer::Buffer(BufferRing *ring, uint16_t id, size, offset = 0)`
Made by `BufferRing::take`. `offset` is where the bytes start inside the buffer (incremental mode).

#### `Buffer::~Buffer()`, move constructor, move assignment
Destructor calls `reset()`. Move constructor takes the ring pointer (source set to null) and size (source set to 0). Move assignment first `reset()`s itself, then takes over. Self-move is ignored.

#### `std::string_view Buffer::data() const`
Empty view if there is no ring; else `{address(id) + offset, size}`. Valid until the Buffer is destroyed.

#### `char *Buffer::mutable_data()`
`const_cast` of `data().data()`, so the bytes can be changed before sending them back. Do not use on an empty Buffer for writing (it returns null).

#### `size()`, `empty()`
`empty()` is `size == 0`; a TCP recv uses an empty buffer to mean "peer closed".

#### `void Buffer::reset()` (private)
If it owns a ring: `BufferRing::release(id)`, then null the ring and size 0.

### `Tsunagi/include/tsunagi/core/buffer_ring.hpp` and `src/core/buffer_ring.cpp` — buffers the kernel picks from

#### `constexpr kBufferGroup` (cpp)
Group id 0. There is one group per loop.

#### `class detail::BufferWaiter`
Interface with `resume()`; implemented by `BufferOperation`. An operation that stopped because the ring was empty.

#### `BufferRing::BufferRing(io_uring &ring, count, buffer_size, huge_page_mode, buffer_mode)`
Allocates `PageMemory` of `count * buffer_size`, calls `io_uring_setup_buf_ring` (with `IOU_PBUF_RING_INC` for Incremental mode); throws `std::system_error` on failure; then `provide`s every id from 0 to count-1. Not copyable or movable.

#### `BufferRing::~BufferRing()`
`io_uring_free_buf_ring`.

#### Getters `group()`, `buffer_size()`, `huge_pages()`, `data()`, `size()`, `available()`
`available()` is the number of buffers not held by the user (the kernel may have already used some).

#### `bool contains(std::string_view data) const`
Is the data inside the ring memory. Used by `Loop::fixed_index`.

#### `char *address(uint16_t id) const`
Start of buffer `id`: base + id * buffer_size.

#### `char *cursor(uint16_t id) const`
Address plus the bytes the kernel already used in that buffer (incremental mode: where the next CQE data starts).

#### `Buffer take(id, consumed, flags)` and `take(id, consumed, flags, offset, size)`
Called when a CQE reports bytes. The short form is `take(id, consumed, flags, 0, consumed)`. The long form: `start = slot.consumed + offset`; adds `consumed` to the slot; `references++`; `finished = !(flags & IORING_CQE_F_BUF_MORE)`; if finished, `available_--` (the kernel left this buffer). Returns `Buffer(this, id, size, start)`. The long form is for when only part of the bytes is for the user (for example UDP, where the header comes first). Also called by `BufferOperation::discard` and the result is dropped at once, which releases it.

#### `void release(uint16_t id)`
Drops one reference. If references remain or the kernel still fills the buffer (`!finished`), return. Otherwise reset the slot to defaults, `provide(id)` it again, and if some operation waits, pop the first waiter and call `resume()`. Edge: `resume` may arm and run user code paths; it runs inside a Buffer destructor.

#### `void provide(uint16_t id)` (private)
`io_uring_buf_ring_add`, `io_uring_buf_ring_advance(1)`, `available_++`.

#### `void park(BufferWaiter*)` / `void unpark(BufferWaiter*)`
Add to the back of `waiters_` / erase from it. FIFO.

#### `struct Slot` (private)
`consumed`, `references`, `finished`.

### `Tsunagi/include/tsunagi/core/buffer_operation.hpp` and `src/core/buffer_operation.cpp` — base of recv operations

Extends `Operation` and `BufferWaiter`. Used by TCP and UDP `RecvOperation`.

#### `BufferOperation::BufferOperation(Loop&, int fd, bool fixed = false)`
`parked_` false.

#### `BufferOperation::~BufferOperation()`
If parked, `unpark` itself so the ring never holds a dead pointer.

#### `bool parked() const`, `bool active() const override`
`active()` is `armed() || parked_`.

#### `void resume() override`
Called by the ring when a buffer is free: `parked_ = false; arm();`.

#### `void wait_for_buffer()` (protected)
Called when the kernel reported no buffers. If `available() > 0` already (callbacks of earlier CQEs gave some back) it arms at once, because nobody would wake it. Else sets `parked_` and registers in the ring.

#### `void leave_park()` (protected)
If parked, clear and `unpark`.

#### `void discard(int res, uint32_t flags) override` (protected)
If the CQE carries a buffer (`IORING_CQE_F_BUFFER`), take it (id = `flags >> IORING_CQE_BUFFER_SHIFT`) and drop it, so the memory goes back.

### `Tsunagi/include/tsunagi/core/timer.hpp` and `src/core/timer.cpp` — timers

#### `enum class TimerMode { Skip, CatchUp }`
Skip: a late timer drops missed runs and continues from now. CatchUp: runs the missed ones one after another.

#### `using TimerCallback = std::function<void()>`

#### `class detail::TimerOperation : public Operation`
Sleeps until an absolute time so a late run does not move the next one. Fields: `next_`, `period_` (0 = run once), `mode_`, `time_`.

- Constructor: `next_ = now + first`. fd is -1.
- `prepare`: converts `next_` (steady clock = CLOCK_MONOTONIC) to `__kernel_timespec` and `io_uring_prep_timeout(..., IORING_TIMEOUT_ABS)`.
- `finish`: if periodic: `next_ += period_`; in Skip mode, if that is already past, `next_ = now + period_`; then `arm()` again BEFORE `deliver()`. Then `deliver()` (pure virtual; the object may be destroyed during it if not armed). The result `res` is ignored.
- `discard`: does nothing.

#### `CallbackTimer` (anonymous class in timer.cpp)
Implements `deliver`: if armed, call `callback_()`; else (one-shot finished) move the callback to a local first, because the timer owner may destroy this object from the callback.

#### `Timer::Timer(Loop&)`, `~Timer()`
Destructor calls `stop()`. Move constructor is defaulted; move assignment stops itself first and then takes loop and operation.

#### `void Timer::after(delay, callback)`
`stop()`, then makes a one-shot `CallbackTimer` and arms it. Replaces whatever the timer was doing.

#### `void Timer::every(period, callback, mode = Skip)`
`stop()`, then a periodic `CallbackTimer` with the first run after one period. Edge: a period of 0 or less would make it one-shot (`period_.count() > 0` is the test).

#### `void Timer::stop()`
`Operation::stop(std::move(operation_))` then reset. Safe to call many times. An active timer keeps `run()` alive because it is a pending SQE.

#### `bool Timer::active() const`
There is an operation and it is armed.

### `Tsunagi/include/tsunagi/core/write_budget.hpp` and `src/core/write_budget.cpp` — counts queued bytes

Constants `kDefaultHighWater` = 1 MiB and `kDefaultLowWater` = 256 KiB; `using DrainCallback = std::function<void()>`.

#### `class detail::WriteBudget`
Members: `pending_`, `high_`, `low_`, `full_`, `drain_`. Idea: after pending goes above high, the socket is "not writable" until it falls to low (hysteresis, so it does not flip on every byte). Example: high 1 MiB, low 256 KiB; you queue 1.5 MiB so `writable()` is false; when sends bring it down to 256 KiB, the drain callback fires once.

- `set_limits(high, low)`: stores them.
- `on_drain(callback)`: stores the callback for the next drain (one callback; a new one replaces it).
- `add(bytes)`: `pending_ += bytes`; if above high, `full_ = true`.
- `remove(bytes)`: `pending_ -= bytes`; if `full_` and `pending_ <= low_`: `full_ = false` and RETURNS the drain callback (the caller runs it, outside of this class); else returns empty. No check for underflow: removing more than added would wrap (unclear: callers keep it in balance, but that is in the TCP/UDP cpp, not in this part).
- `clear()`: pending 0, `full_` false; keeps the drain callback.
- `pending()`, `writable()` (`!full_`).

### `Tsunagi/include/tsunagi/core/write_pool.hpp` — memory for outgoing data (class bodies of `WriteBuffer`, `WriteStats`, `WritePool`; the pool's .cpp is not in this part)

#### `class WriteBuffer`
Memory to build outgoing data in; sending happens from here, never copied. Belongs to the thread of its loop and must die before the loop. Move only. Fields `pool_`, `data_`, `size_`, `capacity_`, `size_class_` (negative means heap).
- `WriteBuffer()` empty; `WriteBuffer(pool, data, capacity, size_class)` made by the pool.
- Destructor and move: same ideas as `Buffer`; the destructor calls `reset()`, which (if there is a pool) calls `WritePool::release(data, capacity, size_class)` and clears the pointers. A moved-from buffer has a null pool, so it gives nothing back. The empty constructor uses size class -1 (heap) with no pool.
- `bool append(std::string_view)`: add at the end; returns false and adds nothing if it does not fit.
- `char *data()`: raw memory to fill directly; then `resize(n)` tells how much is used.
- `bool resize(size)`: false if above capacity.
- `void clear()`: forget bytes, keep memory.
- `std::string_view view() const`, `size()`, `capacity()`.
- `bool pooled() const`: from the pool or from the heap.

#### `struct WriteStats`
`pool_allocations`, `overflow_allocations`, `failed_allocations`, `overflow_bytes` (heap memory in use now). If `failed_allocations` or `overflow_allocations` grow, the pool is too small for the traffic.

#### `class detail::WritePool`
Constructor `WritePool(const LoopOptions&)` (throws `std::system_error`), `allocate(size)` (empty optional if slots and overflow limit are full), `release(data, capacity, size_class)`, `data()`, `size()` (region for registering), `contains(data)`, `stats()`. Private: `SizeClass { slot_size, free }` (the free list is LIFO: the last freed is used first because it is still in the CPU cache), `memory_` (a `PageMemory`), `classes_`, `overflow_limit_`, `stats_`. How `allocate(size)` works (from `src/core/write_pool.cpp`, which belongs to another part): it walks the classes small, medium, large and takes the first one whose slot is big enough AND has a free slot (so a small request can end up in a medium slot when small slots are all used); the returned `WriteBuffer` has the slot size as its capacity. If no slot fits (or the size is above 1 MiB), it uses `malloc` of `max(size, 1)` bytes, as long as `overflow_bytes + capacity` stays within `write_overflow_limit`; otherwise (or if `malloc` fails) it counts `failed_allocations` and returns empty. `release` of a heap buffer calls `free` and lowers `overflow_bytes`; a slot goes back to the end of its class free list. The constructor makes one `PageMemory` big enough for all slots (at least 1 byte, so at least one 2 MiB page) and cuts it into slots in order small, medium, large.

### `Tsunagi/include/tsunagi/fs/file.hpp` — files through the ring (header only here; `src/fs/file.cpp` is not in this part)

Namespace `tsunagi::fs`. Every call goes through the ring and many can run at once.

#### Types
`IoResult` = `std::expected<size_t, error_code>`; `IoCallback`; `DoneResult` = `expected<void, error_code>`; `DoneCallback`; `StatusResult`; `StatusCallback`; `OpenResult` = `expected<File, error_code>`; `OpenCallback`.

#### `struct OpenOptions`
`read` (true), `write`, `create`, `exclusive` (with create, fail if it exists), `truncate`, `directory` (open a folder, only to sync what is in it), `permissions` (0644), `no_follow` (fail with `ELOOP` if the path itself is a symlink; the folders before it can still be symlinks).

#### `struct FileStatus`
`size`, `directory`.

#### `class File`
Destroying a file stops what is still running so the kernel cannot touch freed memory. State is in a private `State` struct behind a `unique_ptr`; `detail::FileOperation` is a friend.
- `File(Loop&, int fd, bool owned = true)`: takes an FD. If not owned, the FD stays open at the end (use this when many loops share one FD; each loop has a borrowing File and the owner keeps it open).
- Move constructor/assignment, destructor (closes an owned FD).
- `static void open(Loop&, std::string path, OpenOptions, OpenCallback)`.
- `void read(uint64_t offset, std::span<char> buffer, IoCallback)`: fills the buffer from the offset; stops early only at end of file; the buffer must stay alive until the callback.
- `void write(uint64_t offset, std::string_view data, IoCallback)`: writes all data; data must stay alive until the callback.
- `void write(uint64_t offset, WriteBuffer buffer, IoCallback)`: the file keeps the buffer until the end.
- private `write(offset, data, WriteBuffer owner, callback)`: both public writes end here; owner is empty when the caller keeps data alive.
- `void sync(DoneCallback, bool data_only = true)`: wait until earlier writes are on disk; `data_only` skips file times when size stays the same.
- `int fd() const` (-1 if moved away), `size_t pending() const` (calls not finished).

#### Free functions
`remove(loop, path, callback, folder = false)` (delete a file or an empty folder), `rename(loop, from, to, callback)` (an existing target is replaced in one step), `make_directory(loop, path, callback, permissions = 0755)`, `status(loop, path, callback)`.

### `Tsunagi/include/tsunagi/net/socket.hpp` — base class and enums of sockets

#### Enums
`Protocol {Tcp, Udp}`; `AcceptMode {Single, Multishot}`; `RecvMode {Single, Multishot}`; `PortMode {Exclusive, Shared}` (Shared = like SO_REUSEPORT: sockets of the same user share the port and the kernel spreads connections); `IpMode {V4, V6, Dual}` (Dual = IPv6 socket that also takes IPv4, IPv4 peers look like `::ffff:1.2.3.4`); `KeepAliveMode {Off, On}`; `WriteMode {Normal, Zctx, ZctxFixed, Coalesced}` (Normal: kernel copies; Zctx: zero copy, the NIC reads user memory, good for big writes; ZctxFixed: zero copy without pinning pages every send, needs `registered_buffers` and data from the pools; Coalesced: queued writes go out in one `sendmsg`, TCP only).

#### `kInvalidFd` = -1.

#### `class net::Socket`
Owns an FD; move only; virtual destructor closes it. `proto()` pure virtual; `fd()`; `set_fd(fd)` closes the old FD and takes the new one; `virtual close()` (safe to call twice); protected `release_fd()` gives up ownership without closing. (The bodies are in `src/net/socket.cpp`, not in this part.)

### `Tsunagi/include/tsunagi/net/options.hpp` — listen/bind options

Constants `kDefaultBacklog` = 4096 (the kernel caps it with `net.core.somaxconn`), `kDefaultKeepAliveIdle` = 60 s, `kDefaultKeepAliveInterval` = 10 s, `kDefaultKeepAliveCount` = 5.

#### `struct ListenOptions`
`accept_mode` (Multishot), `port_mode` (Exclusive), `ip_mode` (V4), `keep_alive_mode` (Off), `backlog`, `keep_alive_idle`, `keep_alive_interval`, `keep_alive_count`.

#### `struct BindOptions`
`port_mode`, `ip_mode`. For UDP.

### `Tsunagi/include/tsunagi/net/address.hpp` — IP address plus port

#### `class net::Address`
Holds a `union` of `sockaddr`, `sockaddr_in`, `sockaddr_in6`.
- `Address()` empty.
- `Address(std::string_view ip, uint16_t port)`: parses the ip; throws `std::system_error` if invalid.
- `Address(const sockaddr*, socklen_t)`: copies an address that the kernel filled (for example from `recvmsg`).
- `static Address any(IpMode, uint16_t port)`: the any-address of a family, for bind.
- `ip()` text; `port()`; `v6()`; `native()` and `size()` for system calls.
(Bodies are in `src/net/address.cpp`, not in this part.)

### `Tsunagi/include/tsunagi/net/tcp/accept_operation.hpp` — accept operation (header)

#### `AcceptResult`, `AcceptCallback`
`std::expected<Stream, error_code>` and a function on it.

#### `class detail::AcceptOperation : public Operation`
Constructor `(Loop&, int fd, AcceptMode)`. `active()` is overridden: a multishot accept waits and retries when the process is out of FDs or memory (private `retrying_` plus a `Timer retry_`). Protected: pure `deliver(AcceptResult)` (object may be destroyed during the call if not armed), `prepare`, `finish`, `discard`. Private: `mode_`, `direct_` (accept into the ring table, used with `FileMode::Fixed`), `retrying_`, `retry_`. (unclear: the retry delay and the exact errors, they are in accept_operation.cpp.)

### `Tsunagi/include/tsunagi/net/tcp/listener.hpp` — TCP listener (header)

#### `class Listener : public Socket`
- `static Listener listen(Loop&, uint16_t port, const ListenOptions& = {})` and `listen(Loop&, string_view ip, port, options)` (only an address of this machine like 127.0.0.1 or ::1). Both throw `std::system_error`.
- `~Listener()` stops the accept; move is defaulted.
- `void on_accept(AcceptCallback)`: throws if closed or already accepting. Multishot calls it again and again and retries when out of FDs or memory (the callback sees these errors); other errors end it; Single calls it once.
- `close()`, `proto()` (Tcp), `mode()`.
- Private: default constructor, `open(...)`, `loop_`, `mode_`, `operation_`.

### `Tsunagi/include/tsunagi/net/tcp/recv_operation.hpp` — TCP recv operation (header)

#### `RecvResult`, `RecvCallback`
`expected<Buffer, error_code>`; an empty Buffer means the peer closed.

#### `class detail::RecvOperation : public BufferOperation`
Constructor `(Loop&, int fd, bool fixed, RecvMode)`. `pause()` stops taking bytes (they wait in the kernel, the TCP window slows the peer; a result already on its way still arrives). `unpause()` starts again where a pause stopped a running recv. `paused()`. `active()` override: a paused recv delivers again after unpause. Protected: pure `deliver`, `prepare`, `finish`. Private flags: `paused_`, `cancelling_` (the recv in the kernel was asked to stop and its last CQE is still to come), `receiving_` (it was receiving when it paused).

### `Tsunagi/include/tsunagi/net/tcp/write_operation.hpp` — TCP write queue (header)

#### `WriteResult`, `WriteCallback`, `kMaxCoalesced` = 64
Most writes that one `sendmsg` can carry.

#### `class detail::WriteOperation : public Operation`
Sends queued writes in order, one SQE at a time. Public: constructor `(Loop&, int fd, bool fixed)`; destructor; `write(string_view, Buffer owner, callback, mode)`; `write(WriteBuffer, callback, mode)`; `send_file(file_fd, owned, offset, size, callback)`; `shutdown(callback)` (the peer sees the end after everything before it is sent); `zero_copy_in_flight()` (a zero copy send is in the kernel and its pages stay in the socket until the peer takes them); `budget()`. Overrides `prepare`, `finish`, `discard`, `uses_fixed_file`.
Private: `enum class Kind {Data, File, Shutdown}`; `struct PendingWrite` (kind, data, owner, mode, offset = bytes done, callback, `write_owner`, `file_fd`, `file_owned`, `file_start`, `file_size`); `enqueue`, `prepare_file` (bytes go from the file to a pipe and from the pipe to the socket), `advance_file`, `close_file`, `prepare_coalesced`, `advance`, `fail(int error)` (fails everything in the queue; this object can be destroyed during it). Members: `writes_`, `sent_`, `in_flight_`, `budget_`, `pipe_[2]` (created for the first file), `piped_`, `msg_`, `iovecs_[64]`.

### `Tsunagi/include/tsunagi/net/tcp/stream.hpp` — TCP connection (header)

#### `class Stream : public Socket`
- `Stream(Loop&, int fd, bool fixed = false)`: takes a connected FD; `fixed` means a direct descriptor.
- `on_recv(RecvCallback, RecvMode = Multishot)`: throws if closed or already receiving.
- `pause_recv()`, `resume_recv()`, `recv_paused()`.
- `write(string_view | Buffer | WriteBuffer, callback = {}, WriteMode = Normal)`: throws if closed; data must stay alive until the callback (for string_view); the callback is called once per write, also after `close()`; writes go out in call order.
- `send_file(int file_fd, offset, size, callback)`: file must stay open until the callback; takes its turn in the queue. `send_file(const std::string &path, callback)`: opens and sends all, throws if it cannot open.
- `shutdown(callback = {})`: finish the queue and tell the peer no more data comes; receiving continues; the callback is the moment to close.
- `close()`: stops operations, closes the FD; unfinished writes fail with `ECANCELED`.
- `pending_bytes()`, `writable()`, `set_write_limits(high, low)`, `on_drain(callback)`, `proto()`, `loop()`.
- Private: `write_operation(const char *name)` (throws if closed), `loop_`, `fixed_`, `recv_`, `write_`.

### `Tsunagi/include/tsunagi/net/udp/recv_operation.hpp` — UDP recv operation (header)

#### `struct Datagram`
`data` (Buffer), `from` (Address), `truncated` (packet was bigger than a buffer, the rest is lost). `RecvResult`, `RecvCallback`.

#### `class detail::RecvOperation : public BufferOperation`
Constructor `(Loop&, int fd, RecvMode)`. `active()` is also true while a multishot recv waits to go on after an error. Protected `deliver`, `prepare`, `finish`. Private `decode_multishot` and `decode_single` (the CQE layout differs between modes), `mode_`, `msg_` (the kernel reads it, and fills it on single shot), `from_` (`sockaddr_in6`, big enough for both families), `retrying_` and `retry_` (the timer of that wait).

### `Tsunagi/include/tsunagi/net/udp/send_operation.hpp` — UDP send queue (header)

#### `SendResult`, `SendCallback`
#### `class detail::SendOperation : public Operation`
Constructor `(Loop&, int fd)`; `send(string_view, Buffer owner, Address to, callback, mode)`; `send(WriteBuffer, Address to, callback, mode)`; `budget()`; overrides `prepare`, `finish`, `discard`. Private `struct PendingSend` (data, owner, to, mode, callback, write_owner), `advance`, `sends_`, `sent_`, `budget_`.

### `Tsunagi/include/tsunagi/net/udp/udp_socket.hpp` — UDP socket (header)

#### `class UdpSocket : public Socket`
- `static bind(Loop&, uint16_t port, const BindOptions& = {})` and `bind(Loop&, string_view ip, port, options)`; both throw `std::system_error`.
- `on_recv(RecvCallback, RecvMode = Multishot)`: throws if closed or already receiving. Multishot goes on after an error: the callback gets it and the socket receives again 100 ms later. Multishot cannot work with `BufferMode::Incremental`: it throws `ENOTSUP`.
- `send_to(string_view | Buffer | WriteBuffer, const Address &to, callback = {}, WriteMode = Normal)`: throws if closed; callback is called once per send, also after `close()`; a failed packet does not affect the next ones.
- `close()` (unfinished sends fail with `ECANCELED`), `pending_bytes()`, `writable()`, `set_write_limits`, `on_drain`, `proto()`.
- Private: `open(...)`, `send_operation(name)`, `loop_`, `recv_`, `send_`.

## Settings, constants and limits

| Name | Value | Meaning |
|---|---|---|
| `kDefaultBufferCount` | 256 | receive buffers per loop, power of two |
| `kDefaultBufferSize` | 4 KiB | size of one receive buffer |
| `kWriteSmallSize` / `Medium` / `Large` | 4 KiB / 64 KiB / 1 MiB | write pool slot sizes |
| `kDefaultWriteSmallCount` / `Medium` / `Large` | 256 / 32 / 4 | write pool slots |
| `kDefaultWriteOverflowLimit` | 64 MiB | heap bytes allowed when the pool is full |
| `kDefaultEntries` | 4096 | SQ size (CQ is 4x) |
| `kDefaultFixedFiles` | 65536 | direct descriptor table size (FileMode::Fixed) |
| `kDefaultBusyPollUs` | 50 | NAPI busy poll time |
| `kDefaultHighWater` / `kDefaultLowWater` | 1 MiB / 256 KiB | write budget limits |
| `kDefaultBacklog` | 4096 | listen queue (kernel caps with somaxconn) |
| `kDefaultKeepAliveIdle` / `Interval` / `Count` | 60 s / 10 s / 5 | TCP keep alive |
| `kMaxCoalesced` | 64 | writes in one coalesced sendmsg |
| `kCqMultiplier` (loop.cpp) | 4 | CQ size factor |
| `kSqThreadIdle` (loop.cpp) | 1000 ms | SQPOLL thread idle time |
| `kRegisteredRegions`, `kReceiveRegion`, `kWriteRegion` | 2, 0, 1 | registered buffer regions |
| `kBufferGroup` (buffer_ring.cpp) | 0 | provided buffer group id |
| `kHugePageSize` (page_memory.cpp) | 2 MiB | huge page size; sizes round up to it |
| `kInvalidFd` | -1 | closed socket FD |
| CMake `TSUNAGI_SANITIZE` | OFF | ASan + UBSan build |

## Things that bite

- A `Loop` is single-thread. Only `post()` is thread safe. Everything else, including `stop()` and `next_tick()`, must run on the loop thread.
- `Loop::post` holds the mutex while it writes the eventfd on purpose; do not "optimize" the write out of the lock, a waiter may destroy the loop right after.
- `Loop::get_sqe` increments `pending_` at once; an SQE that is fetched must be prepared. `has_work()` is `pending_ > 1` because the Waker is always one pending SQE.
- `Loop::reap` marks the CQE as seen before calling `complete`; `complete` may delete the object, so never touch the object after `finish`/`deliver`.
- `Operation::arm` sets `armed_` after `prepare`; `Operation::complete` clears it when `IORING_CQE_F_MORE` is missing. Multishot CQEs keep `armed_` true.
- A `Buffer` must be destroyed before its `Loop` (the ring memory is freed in the loop destructor). Same for `WriteBuffer`. A live `Buffer` also holds a ring slot: hoarding buffers makes receive operations park (`BufferOperation::wait_for_buffer`).
- `BufferRing::release` can call `resume()` of a parked operation, so destroying a `Buffer` can arm an SQE.
- `Loop::close_fd` closes through the ring on purpose; closing by hand could let a reused number be hit by a queued operation. The destructor submits queued closes first.
- Incremental buffers (`BufferMode::Incremental`) cannot be used with UDP multishot recv (`ENOTSUP`).
- `registered_buffers` pins memory; both regions count against `ulimit -l`. `fixed_index` returns -1 without it, so `ZctxFixed` does not work.
- `Sqpoll` and `DEFER_TASKRUN` are exclusive; `Sqpoll` uses a CPU all the time.
- `WriteBudget::remove` returns the drain callback instead of calling it: the caller must run it (after its own state is safe).
- `Timer::every` with a non-positive period behaves as a one-shot (see `TimerOperation::finish`).
- `Loop` constructor catch block and destructor must free in the same order: write pool, buffers, ring, eventfd. Keep that when adding members.
- `LoopOptions::buffer_count` must be a power of two (rule of the kernel ring; no check in this code).

## How to change it

1. **Add a new loop option** (for example a new ring feature flag): add the field (and a default constant, if any) to `LoopOptions` in `include/tsunagi/core/options.hpp`; read it in the `Loop::Loop` constructor in `src/core/loop.cpp`, and if it needs setup that can fail, put it inside the try block so the catch cleans up. If it needs freeing, free it in both the catch block and `Loop::~Loop`.
2. **Add a new kind of operation** (a new SQE type): derive from `detail::Operation` (or `BufferOperation` if it receives into provided buffers); implement `prepare`, `finish`, `discard`; call `arm()`; to deliver to a callback derive again with `CallbackOperation<YourOp, Result>` (see `stream.cpp`), and stop it with `Operation::stop` from the owner's destructor. The new `.cpp` is picked up by the CMake glob automatically (re-run CMake; `CONFIGURE_DEPENDS` does it on build).
3. **Add a new timer behavior**: add a value to `TimerMode` in `timer.hpp` and handle it in `TimerOperation::finish` in `timer.cpp`.
4. **Change the default write pool or limits**: edit the constants in `options.hpp` (`kWrite*`, `kDefaultWrite*`) or `kDefaultHighWater` / `kDefaultLowWater` in `write_budget.hpp`; check `Loop::write_stats()` under load to see if the pool is too small.
5. **Add a thread-safe entry point**: do not add locks inside the loop; call `post` with a function that runs the work on the loop thread.
