# tsunagi-core — part 2: write pool, files, addresses, sockets, TCP and UDP

## What this part is

Tsunagi is the network engine of the Ansekai project (Ansekai is the game backend; Tsunagi is the io_uring engine under it). io_uring is a Linux kernel feature: you put requests (SQE, "submission queue entry") in a ring, the kernel works on them, and puts answers (CQE, "completion queue entry") in a second ring. A `Loop` is one thread with one ring. Everything in this part runs on a loop thread and is callback based: you start something and give a function; the function is called later with the result.

This part holds the second half of the core library (the `src` files of `tsunagi-core`, chunk 1): (1) the memory pool for outgoing data (`write_pool.cpp`), (2) asynchronous file calls (`fs/file.cpp`, used by Kura, the object store), (3) the IP address class and the socket base class, (4) TCP: listener, accept, receive, stream, queued writes, and (5) UDP: receive, send, socket. The files of the first half (loop, buffers, timers, operation base class, `write_budget.cpp`, ...) are described in part 1. Here I read `write_budget.cpp` only because the sockets use it; it is short, so I describe it in the files section as a helper.

Rules that hold everywhere: objects belong to the thread of their loop (no locks), memory handed to the kernel must stay alive until the callback, and an object that is destroyed while the kernel still holds a request is "stopped": the loop keeps the request alive until its last CQE arrives.

## How it works from start to finish

Listening and receiving on TCP:

```
Listener::listen -> open(): socket, options, bind, listen   (throws on error)
Listener::on_accept(cb) -> CallbackAccept (AcceptOperation) -> arm()
   kernel accepts -> AcceptOperation::finish -> Stream(loop, fd, direct_) -> cb(Stream)
Stream::on_recv(cb) -> CallbackRecv (RecvOperation) -> arm()
   kernel fills a provided buffer -> RecvOperation::finish -> buffers.take -> cb(Buffer)
```

Writing on TCP:

```
Stream::write(...) -> write_operation() creates WriteOperation once
   -> WriteOperation::write -> enqueue(): push_back, budget_.add, arm() if idle
   prepare(): SQE for the FRONT write only (one SQE at a time = order is kept)
   finish() -> advance(): pop finished writes, budget_.remove, arm() again, call callbacks, then the drain callback
```

UDP is the same shape: `UdpSocket::on_recv` makes a `RecvOperation` (recvmsg), `send_to` queues into a `SendOperation`.

Files: `File::open` (path call, owned by the loop via `retire`) gives a `File`; `read`/`write`/`sync` make a `FileOperation` stored in the file's `State::operations`; when it finishes it removes itself and calls your callback.

Write memory: `Loop::allocate(size)` (in loop.cpp, part 1) asks `WritePool::allocate`; you fill the `WriteBuffer` and hand it to `Stream::write` / `UdpSocket::send_to` / `File::write`. When the buffer dies it goes back to the pool through `WritePool::release`.

## Files

### `src/core/write_pool.cpp` — memory for outgoing data (WriteBuffer, WritePool)

When you send data, the kernel reads it straight from your memory, so the memory must stay put until the send ends. `WritePool` owns one big mmap region cut into slots of three sizes (small 4 KB, medium 64 KB, large 1 MB; counts come from `LoopOptions`). When a size class is empty or the data is bigger than a large slot, it falls back to `malloc`, but only up to `write_overflow_limit` bytes. Because the region is one block, it can be registered with the ring (fixed buffers, used by `WriteMode::ZctxFixed`). "Mmap region" is handled by `PageMemory` (part 1), which can use huge pages.

#### File-level usings and constant `kHeapClass`
`kHeapClass = -1` is the "size class" number meaning the memory came from the heap, not from a slot. The `using` lines are short names. Private to this file.

#### `region_size(options)` (anonymous namespace)
Adds up `count * slot size` for the three classes. Used only by the `WritePool` constructor to size the mmap region.

#### `WriteBuffer::WriteBuffer()` (default)
An empty buffer: no pool, no data, size 0, capacity 0, class heap. It is what `File::write` / `PendingWrite` use for "no owner". Destroying it does nothing.

#### `WriteBuffer::WriteBuffer(pool, data, capacity, size_class)`
Real buffer, made only by `WritePool::allocate`. Takes the pointer and remembers which pool and class to give it back to. Size starts at 0.

#### `WriteBuffer::~WriteBuffer()`
Calls `reset()`, which gives the memory back to the pool.

#### Move constructor and move assignment
Buffers own memory so they can be moved, not copied (copy is deleted in the header). Move takes pool, data, size, capacity from the other (which becomes empty, using `std::exchange`) and copies the class. Move assignment first calls `reset()` to release what it holds. Self-move is ignored. Note: the moved-from buffer keeps its old `size_class_` value but has no pool, so it releases nothing.

#### `WriteBuffer::append(data)`
Copies bytes to the end. Returns `false` and adds nothing if they do not fit in the remaining capacity. Example: capacity 4096, size 4000, append 100 bytes returns false. Pure memory copy, no allocation.

#### `WriteBuffer::data()`
Returns the raw pointer to fill directly. After filling, call `resize` to say how much is used. Danger: it returns the start, not the end (not `data()+size()`).

#### `WriteBuffer::resize(size)`
Sets the used size. Returns `false` if above capacity. Does not zero or touch the bytes.

#### `WriteBuffer::clear()`
Sets size to 0 but keeps the memory.

#### `view()`, `size()`, `capacity()`, `pooled()`
Getters. `view()` returns a `string_view` over the used bytes (this is what the write queues send). `pooled()` is true when the memory is a slot (not heap).

#### `WriteBuffer::reset()` (private)
If it has a pool, calls `pool_->release(data_, capacity_, size_class_)` and clears all fields. An empty buffer (no pool) does nothing. Called by destructor and move assignment. The pool must outlive the buffer (the header says: it must die before the loop).

#### `WritePool::WritePool(options)`
Makes the `PageMemory` of `max(region_size, 1)` bytes with `huge_page_mode`, keeps `write_overflow_limit`, and builds three `SizeClass` entries (slot size + free list). Then it walks the region and pushes each slot address into its class's free list in order: all small first, then medium, then large. Throws `std::system_error` if the mmap fails (from `PageMemory`). Created by the `Loop` constructor (`write_pool_ = std::make_unique<detail::WritePool>(options_)` in `loop.cpp`), and the loop frees it in its destructor.

#### `WritePool::allocate(size)`
Goes through classes small, medium, large. The first class where `size <= slot_size` and the free list is not empty gives its LAST free slot (the one freed most recently, still warm in the CPU cache), counts `pool_allocations`, and returns a buffer whose capacity is the whole slot size (not `size`). Note it will move up to a bigger class if the small ones are empty.
If no slot is available: capacity is `max(size, 1)` (zero size still needs a real pointer). If `capacity > overflow_limit_ - overflow_bytes` it counts `failed_allocations` and returns `std::nullopt`. Else `malloc`; on `nullptr` also failed; on success counts `overflow_allocations` and adds to `overflow_bytes`, returns a heap-class buffer. Callers must check the optional (they get empty when the pool and limit are full).

#### `WritePool::release(data, capacity, size_class)`
Heap class: `free` and subtract capacity from `overflow_bytes`. Slot class: push the pointer back on that class's free list. No check for double release.

#### `WritePool::data()`, `size()`
Start and size of the region, for registering with io_uring as a fixed buffer.

#### `WritePool::contains(data)`
True when the whole `string_view` lies inside the region. Used by `Loop::fixed_index` (part 1; it returns -1 unless `registered_buffers` is on, then the index of the write region if `contains` is true) so sends can use `send_zc_fixed`.

#### `WritePool::stats()`
Returns the counters (`WriteStats`: `pool_allocations`, `overflow_allocations`, `failed_allocations`, `overflow_bytes`). They show if the pool is too small.

### `src/core/write_budget.cpp` — queue byte counter (WriteBudget)

Used by `WriteOperation` (TCP) and `SendOperation` (UDP). It counts bytes waiting to be sent so the user can slow down for a slow peer. It has a high limit and a low limit (hysteresis): above high the socket is "not writable"; it becomes writable again only after dropping to low. Defaults in the header: `kDefaultHighWater` = 1 MiB, `kDefaultLowWater` = 256 KiB.

#### `set_limits(high, low)`
Stores the two limits. No check that low <= high.

#### `on_drain(callback)`
Stores one function (replaces the old one) to call when the queue drains.

#### `add(bytes)`
Adds to `pending_`; if `pending_ > high_` sets `full_ = true`.

#### `remove(bytes)`
Subtracts. If `full_` and `pending_ <= low_`, clears `full_` and RETURNS a copy of the drain callback (the caller must call it, after its own work). Otherwise returns an empty function. It does not underflow-check: removing more than added would wrap (callers only remove what was added).

#### `clear()`
Pending = 0 and not full. The drain callback is not called.

#### `pending()`, `writable()`
Getters; `writable()` is `!full_`.

### `src/fs/file.cpp` — files through io_uring (File, FileOperation, path calls)

Reads, writes, fsync, open, delete, rename, make directory and status, all through the ring. Used by Kura (`Kura/src/open.cpp`, `engine.cpp`) and the fs tests. Two kinds of calls: calls on an open file (owned by the `File`'s state map) and calls on a path (owned by the loop through `retire`, because there is no `File` object to hold them).

#### `tsunagi::fs::detail::FileOperation` (class)
One call. It subclasses `tsunagi::detail::Operation` (the SQE base class, part 1). `Kind` enum: `Read, Write, Sync, Open, Remove, Rename, Folder, Status`. Fields: `kind_`, `owner_` (the file's `State`, or null for path calls), `offset_`, `target_` (read buffer), `data_` (write view), `buffer_` (a `WriteBuffer` that keeps owned write data alive), `size_`, `done_` (bytes done so far), `flags_`, `mode_`, `path_`, `other_path_` (rename target), `status_` (a `statx`), and `callback_` (a `std::variant` of the four callback types). It finishes once even if the kernel needs many steps.

#### `struct File::State`
Holds `loop`, `fd`, `owned` (close on destroy or not), and `operations`: map from raw pointer to `unique_ptr<FileOperation>` (the file owns its running calls).

#### `error_of(res)` (anonymous)
Turns a negative CQE result (`-errno`) into `std::error_code(-res, system_category())`.

#### `step(left)` (anonymous)
The length of the next read or write step, at most `kMaxStep`.

#### `start_path(loop, operation, callback)` (anonymous template)
Stores the callback, calls `arm()`, then `loop.retire(operation)` so the loop keeps it alive until `release` in `leave()` (or until the end of the loop). Used by `open`, `remove`, `rename`, `make_directory`, `status`.

#### `FileOperation::prepare(sqe)`
Fills the SQE by kind. Read and write continue from `done_`: buffer pointer `+ done_`, length `size_ - done_`, file offset `offset_ + done_` (this is how short reads/writes resume). Sync uses `fsync` with `flags_`. Open uses `openat` with `AT_FDCWD`. Remove uses `unlinkat` (flag `AT_REMOVEDIR` for folders). Rename uses `renameat`. Folder uses `mkdirat`. Status uses `statx` asking for `STATX_SIZE | STATX_TYPE`. The length goes through `step(left)`, which is `min(left, kMaxStep)`: a call with more than 2 GiB takes several steps, each goes on where the last one ended.

#### `FileOperation::finish(res, flags)`
Decodes the CQE:
- `-EAGAIN` / `-EINTR`: calls `arm()` again, the call is not over.
- Read/Write: `res < 0` gives an error. `res == 0` is end of file for a read (delivers `done_` bytes) but for a write it is an error `EIO` (a write that moves nothing would loop forever). Otherwise `done_ += res`; if `done_ < size_` it arms again for the rest (a short step, or one of several for a long call); else delivers `done_`.
- Open: error, or a new `File(loop(), res)` (owned).
- Status: error, or `FileStatus{ stx_size, S_ISDIR(stx_mode) }`.
- Everything else (sync, remove, rename, folder): success or error through `DoneResult`.
After `deliver` the object is gone, so nothing may touch `this` afterwards.

#### `FileOperation::discard(res, flags)`
Called for the last CQE of a stopped call. If it was an Open that succeeded (`res >= 0`) the new FD has no owner, so it is closed with `::close`. Other kinds have nothing to free.

#### `FileOperation::deliver<Callback, Result>(result)` (private template)
Moves the callback out of the variant, calls `leave()` (which frees this object), and then calls the callback if it is not empty. The order matters: the callback may destroy the `File`.

#### `FileOperation::leave()` (private)
Path call (`owner_` null): `loop().release(this)`. File call: `owner_->operations.erase(this)`. Either way the object is destroyed here.

#### `File::File(loop, fd, owned = true)`
Makes the `State`. If `owned` is false the fd is not closed on destroy (used when several loops share one FD; its real owner keeps it open).

#### `File::File(File&&)` (default) and `File::operator=(File&&)`
Move assignment first moves the current content into a temporary `old` (so it is destroyed, stopping its calls and closing its FD), then takes the other's state. Self-move is ignored. After a move the old file has no state: `fd()` is -1 and `pending()` is 0.

#### `File::~File()`
If it has no state (moved away) nothing happens. Else for every running call: set `owner_` to null and `Operation::stop(...)` it, so the loop keeps it (and its buffer) until the kernel's last CQE. `Operation::stop` (operation.cpp) does this only if the call is armed: it marks it cancelled, asks the loop to cancel the request (`loop->cancel`) and hands it to `loop->retire`; a call that is not armed is simply destroyed. The callback of a stopped call is not called (`discard` runs instead). Then the map is cleared and the FD is closed if owned. Note: a read buffer you gave to `read` may still be written by the kernel until that last CQE, so keep it alive even after destroying the `File`.

#### `File::open(loop, path, options, callback)` (static)
Builds flags: always `O_CLOEXEC`. `directory` gives `O_DIRECTORY | O_RDONLY` (only to sync a folder). Else `O_RDWR` if both read and write, `O_WRONLY` if only write, else `O_RDONLY`. Then adds `O_CREAT`, `O_EXCL`, `O_TRUNC` as asked. Mode is `options.permissions` (default 0644). Path call, so it uses `start_path`. The callback gets `OpenResult` (a `File` or an error).

#### `File::read(offset, buffer, callback)`
Reads into a caller buffer from `offset`; it continues until the buffer is full or end of file, so the result can be smaller than the buffer only at EOF. An empty buffer calls the callback at once with 0 (before the operation is stored). The buffer must stay alive until the callback. Many reads may run at the same time. Stores the call in `state_->operations`, then `arm()`.

#### `File::write(offset, string_view, callback)`
Forwards to the private one with an empty `WriteBuffer` (caller keeps data alive).

#### `File::write(offset, WriteBuffer, callback)`
Takes the view of the buffer first, then forwards with the buffer as owner (the call keeps the pool memory alive until the end).

#### `File::write(offset, string_view, WriteBuffer owner, callback)` (private)
Both writes end here. Empty data calls the callback with 0. Otherwise builds the `Write` call, moves the owner in (the `data_` view points into it), stores it and arms. The whole data is written, in steps if needed.

#### `File::sync(callback, data_only = true)`
`fsync`; with `data_only` it uses `IORING_FSYNC_DATASYNC` (skips file times when size is unchanged). It waits for "what was written before", but io_uring does not order SQEs by itself (unclear: whether the caller must wait for write callbacks first; the header says only "what was written before").

#### `File::fd()`, `File::pending()`
FD or -1 if moved away; count of calls still running.

#### `tsunagi::fs::remove(loop, path, callback, folder = false)`
`unlinkat`; with `folder` it removes an empty directory. Path call.

#### `tsunagi::fs::rename(loop, from, to, callback)`
`renameat`, a file at the new name is replaced in one step (kernel behavior). Used for the "write temp file then rename" pattern: Kura (`Kura/src/engine.cpp`) renames a temporary snapshot file to `snapshot` this way.

#### `tsunagi::fs::make_directory(loop, path, callback, permissions = 0755)`
`mkdirat`. Fails with EEXIST if it exists (kernel behavior).

#### `tsunagi::fs::status(loop, path, callback)`
`statx`; gives `FileStatus{size, directory}`.

### `src/net/address.cpp` — IPv4/IPv6 address (Address)

`Address` wraps a union of `sockaddr`, `sockaddr_in`, `sockaddr_in6`.

#### `Address::Address()`
Zero-fills the big `sockaddr_in6` and sets family `AF_INET`. So an empty address is `0.0.0.0:0`.

#### `Address::Address(ip, port)`
Tries `inet_pton` as IPv4; if it works sets the port (network order). Else tries IPv6, sets family and port. If neither parses it throws `std::system_error(EINVAL, "inet_pton")`. Example: `Address("::1", 80)`. The text is copied into a `std::string` because `inet_pton` needs a NUL end.

#### `Address::Address(addr, size)`
Copies what the kernel wrote (for example a peer address) with `memcpy`, at most `sizeof(sockaddr_in6)` bytes. Does not check the family is IPv4/IPv6 (other families would look like IPv4 in `v6()`/`ip()`).

#### `Address::any(mode, port)` (static)
`IpMode::V4` gives `0.0.0.0`, V6 and Dual give `::`. (Dual vs V6 is decided later by the `IPV6_V6ONLY` socket option.) Used by `Listener::listen(port)` and `UdpSocket::bind(port)`.

#### `Address::ip()`
Text of the address with `inet_ntop` (IPv4-mapped IPv6 shows like `::ffff:1.2.3.4`).

#### `Address::port()`
Port in host order.

#### `Address::v6()`
True if the family is `AF_INET6`.

#### `Address::native()`, `Address::size()`
Pointer for system calls; its size (`sockaddr_in6` or `sockaddr_in`).

### `src/net/socket.cpp` — base class that owns an FD (Socket)

Base of `Listener`, `Stream`, `UdpSocket`. Holds one FD, closes it on destroy; move only. `kInvalidFd = -1` is in the header.

#### `Socket::Socket()` / `~Socket()`
Starts with `kInvalidFd`. Destructor calls `close()` (note: it is a virtual call but in a destructor it runs the Socket version; that is why subclasses call their own `close()` in their destructors).

#### Move constructor and move assignment
Take the FD (`std::exchange` leaves the other with `kInvalidFd`). Assignment closes the current FD first. Self-move ignored.

#### `Socket::fd()`, `set_fd(fd)`
`set_fd` does nothing if it is the same FD; otherwise closes the old one and takes ownership of the new one.

#### `Socket::release_fd()` (protected)
Gives up ownership without closing and returns the FD. Used by `Stream::close` and `UdpSocket::close` to hand the FD to the loop to close later.

#### `Socket::close()`
Closes and resets if open; safe to call twice. Virtual, overridden by the subclasses.

### `src/net/tcp/accept_operation.cpp` — accepting connections (AcceptOperation)

Submits accept requests and decodes results. It does not decide how results are delivered: `deliver()` is pure virtual, `CallbackOperation` fills it in (callback style), so another API (such as coroutines) can come later.

#### `kRetryDelay`
100 ms. How long to wait before accepting again when the process is out of FDs or memory.

#### `AcceptOperation::AcceptOperation(loop, fd, mode)`
Stores the mode, sets `direct_` true when `loop.options().file_mode == FileMode::Fixed` (accepted sockets go into the ring's table of direct descriptors), `retrying_` false and builds the retry `Timer`.

#### `AcceptOperation::active()`
True if armed in the kernel or waiting for the retry timer. `Listener::on_accept` uses it to refuse a second `on_accept`.

#### `AcceptOperation::prepare(sqe)`
Four cases: direct+multishot (`multishot_accept_direct`), direct+single (`accept_direct` with `IORING_FILE_INDEX_ALLOC`, the kernel chooses the slot), normal+multishot (`SOCK_CLOEXEC`), normal+single. Direct descriptors are not in the FD table so they have nothing to close on exec.

#### `AcceptOperation::finish(res, flags)`
`multishot_ended` is true when the operation is no longer armed but the mode is multishot (the kernel ended it; it can do that at any time). If it ended with success or `-ECONNABORTED`, re-arm at once. If it ended with `-EMFILE`, `-ENFILE`, `-ENOBUFS` or `-ENOMEM`, set `retrying_` and re-arm after `kRetryDelay` through the timer (connections wait in the backlog meanwhile). Then deliver: an error (`res < 0`, the callback sees even the retryable ones) or `Stream(loop(), res, direct_)`. For other errors on a multishot that ended it is not re-armed, so accepting stops (header: "other errors end it").

#### `AcceptOperation::discard(res, flags)`
A stopped accept that still got a connection: close it (`loop().close_fixed(res)` for direct, `::close(res)` otherwise) so it does not leak.

### `src/net/tcp/listener.cpp` — TCP server socket (Listener)

#### Usings
`CallbackAccept` = `CallbackOperation<AcceptOperation, AcceptResult>`.

#### `Listener::listen(loop, port, options)` and `listen(loop, ip, port, options)`
Both call `open` with `Address::any(options.ip_mode, port)` or `Address(ip, port)`. The second form binds one local address (e.g. `127.0.0.1`), which is how local-only listening is done. Throws `std::system_error` on any failure. Callers: Ansekai http server, link server, peers (`Listener::listen`).

#### `Listener::open(loop, address, options)` (private static)
Steps, in order: create the socket `SOCK_STREAM | SOCK_CLOEXEC` (the `Listener` already owns the FD, so a throw later closes it); for IPv6 set `IPV6_V6ONLY` to true unless `ip_mode == Dual`; `SO_REUSEADDR`; `TCP_NODELAY` (accepted sockets inherit it); if `keep_alive_mode == On`: `SO_KEEPALIVE`, `TCP_KEEPIDLE`, `TCP_KEEPINTVL`, `TCP_KEEPCNT`; if `port_mode == Shared`: `SO_REUSEPORT`; `bind`; `listen(backlog)`. A local lambda `set_option` throws on `setsockopt` failure. Defaults are in `net/options.hpp`.

#### `Listener::~Listener()`
Calls `close()`.

#### `Listener::on_accept(callback)`
Throws `EBADF` if closed, `EALREADY` if an accept is already active. Creates `CallbackAccept` and arms. Multishot keeps calling the callback; Single calls once.

#### `Listener::close()`
`Operation::stop(operation_)` then `Socket::close()`. Stop comes first so the kernel stops using the FD.

#### `Listener::proto()`, `Listener::mode()`
`Protocol::Tcp`; the accept mode.

### `src/net/tcp/recv_operation.cpp` — receiving bytes (RecvOperation)

Base class on `BufferOperation` (a request that receives into the loop's "provided buffers": the kernel picks a free buffer from a ring, `buf_group`). It adds pause/unpause on top.

#### `RecvOperation::RecvOperation(loop, fd, fixed, mode)`
Sets mode, `paused_`, `cancelling_`, `receiving_` all false.

#### `RecvOperation::pause()`
Does nothing if already paused. Sets `paused_`, remembers in `receiving_` if it was armed or parked (waiting for a buffer). If parked, leaves the park. Else if armed and not already cancelling, sets `cancelling_` and asks the loop to cancel the request. Bytes then wait in the kernel socket buffer and TCP's window slows the peer. A result already on its way still arrives. Called by `Stream::pause_recv` (the http server uses it).

#### `RecvOperation::unpause()`
Clears `paused_`. If it was receiving and is not armed (the cancel already finished), arm again. If a cancel is still in flight the last CQE (in `finish`) restarts it.

#### `RecvOperation::paused()`, `active()`
`active()` is true also while paused and `receiving_`, so `on_recv` cannot be called again while paused.

#### `RecvOperation::prepare(sqe)`
Multishot: `recv_multishot`; single: `recv` with length `buffers.buffer_size()`. Both set `IOSQE_BUFFER_SELECT` and `buf_group`, so the kernel chooses the buffer.

#### `RecvOperation::finish(res, flags)`
1. If `cancelling_` and no longer armed: clear it; if the result is `-ECANCELED`, re-arm when not paused and was receiving, then return (no delivery).
2. `-ENOBUFS`: no free buffer. If not paused, `wait_for_buffer()` (parks until the user returns buffers); paused: nothing.
3. Other negative: deliver the error.
4. Else, if the CQE has `IORING_CQE_F_BUFFER`, `buffers.take(id, res, flags)` gives a `Buffer`; for `res == 0` the buffer stays empty, which means the peer closed.
5. If multishot ended (not armed), `res > 0` and not paused, re-arm.
6. Deliver the buffer.

### `src/net/tcp/stream.cpp` — one TCP connection (Stream)

Owns the FD, a `RecvOperation` and a `WriteOperation` (created lazily).

#### Usings
`CallbackRecv` = `CallbackOperation<RecvOperation, RecvResult>`.

#### `Stream::Stream(loop, fd, fixed)`
Stores loop and `fixed_` (the FD is an index into the ring's table), and `set_fd(fd)`.

#### `Stream::~Stream()`
Calls `close()`.

#### `Stream::on_recv(callback, mode)`
Throws `EBADF` if closed, `EALREADY` if receiving is active (also while paused). Creates `CallbackRecv`, arms. Default mode `Multishot`.

#### `Stream::pause_recv()`, `resume_recv()`, `recv_paused()`
Forward to the recv operation if it exists.

#### `Stream::write(string_view, callback, mode)`
Queues the data without copying; the data must stay alive until the callback. The callback is called once for every write, also after `close()` (then with `ECANCELED`). Order of calls is order of sending.

#### `Stream::write(Buffer, callback, mode)`
Takes the view first, then queues with the received `Buffer` as owner.

#### `Stream::write(WriteBuffer, callback, mode)`
Queues a pool buffer (`Loop::allocate`), the queue keeps it.

#### `Stream::send_file(file_fd, offset, size, callback)`
Queues a file part; the caller owns the FD (`owned = false`) and must keep it open until the callback.

#### `Stream::send_file(path, callback)`
Opens the file (`O_RDONLY | O_CLOEXEC`), `fstat` for its size, queues it with `owned = true` (the write operation closes it). Throws `std::system_error` for `open` / `fstat` errors (on `fstat` failure it closes the FD first). Note: `write_operation("send_file")` is called BEFORE opening, so a closed stream throws `EBADF` first. The size is read once; if the file grows or shrinks later, a shorter file ends the write early (see `advance_file`).

#### `Stream::shutdown(callback)`
Queues a "shutdown write side" after everything already queued. Receiving continues; the callback is the time to close.

#### `Stream::write_operation(name)` (private)
Throws `EBADF` if closed (name goes into the message), creates `WriteOperation(loop, fd, fixed)` on first use.

#### `Stream::pending_bytes()`, `writable()`, `set_write_limits(high, low)`, `on_drain(callback)`
Window onto the `WriteBudget`. `pending_bytes` is 0 and `writable` is true if no write operation exists yet. `set_write_limits` and `on_drain` create the write operation (and throw on a closed stream).

#### `Stream::close()`
Order matters:
1. `reset` = a zero copy send is in flight (`zero_copy_in_flight()`); `queued` = receive or write is armed in the kernel.
2. Stop recv and write operations (`Operation::stop`; unfinished writes fail with `ECANCELED`).
3. Fixed (direct) FD: `loop_->close_fixed(release_fd(), reset)`.
4. If no FD: return.
5. If `reset`: set `SO_LINGER {1, 0}` so close sends a TCP reset and drops pages held by the zero copy send (otherwise a peer that stopped reading could keep them forever).
6. If something was queued: `loop_->close_fd(release_fd())`, closing through the loop after the cancels so a new socket with the same FD number cannot be hit by an old request. Else plain `Socket::close()`.

#### `Stream::proto()`, `Stream::loop()`
`Protocol::Tcp`; the loop pointer.

### `src/net/tcp/write_operation.cpp` — queue of TCP writes (WriteOperation)

Keeps a `std::deque<PendingWrite>` and sends only the front item with one SQE at a time, so writes cannot pass each other. Kinds: `Data`, `File`, `Shutdown`.

#### `kPipeSize`
1 MiB (`1024 * 1024`), the most a pipe takes without privileges by default. Also the max step size for file sending.

#### `WriteOperation::WriteOperation(loop, fd, fixed)`
Zeroes counters; `pipe_` is `{-1, -1}` (made when the first file is sent).

#### `WriteOperation::~WriteOperation()`
Closes owned files of items still in the queue and the pipe ends.

#### `write(string_view, owner, callback, mode)`
Builds a `Data` item and calls `enqueue(item, data.size())`.

#### `write(WriteBuffer, callback, mode)`
Same but the item keeps the buffer in `write_owner`; the view was taken before the move.

#### `send_file(file_fd, owned, offset, size, callback)`
Creates the pipe on first use with `pipe2(O_CLOEXEC)`; on failure closes the file if owned and throws `std::system_error(... "pipe2")`. Tries `F_SETPIPE_SZ` to 1 MiB (ignored if it fails). Builds a `File` item and enqueues with `size` bytes. File sending goes file -> pipe -> socket with `splice` (no copy to user space).

#### `shutdown(callback)`
Enqueues a `Shutdown` item with 0 bytes.

#### `zero_copy_in_flight()`
True when armed and the front item is `Data` in mode `Zctx` or `ZctxFixed`. Used by `Stream::close` to decide on a TCP reset.

#### `budget()`
Reference to the `WriteBudget`.

#### `enqueue(pending, bytes)` (private)
Push to the back, `budget_.add(bytes)`, and `arm()` only if not already armed (only one send runs at a time).

#### `prepare(sqe)`
Sets `in_flight_ = 1`. `Shutdown`: `shutdown(fd, SHUT_WR)`. `File`: `prepare_file`. Data: the not yet sent part `rest` (at most `kMaxStep` bytes, `advance` sends what is behind it with the next SQE), and `loop().fixed_index(rest)` (>= 0 if the memory is registered). By mode: `Coalesced` -> `prepare_coalesced`; `ZctxFixed` with index -> `send_zc_fixed`, else falls through to `Zctx` -> `send_zc`; `Normal` -> `send`. All use `MSG_NOSIGNAL` (no SIGPIPE).

#### `prepare_file(sqe, pending)`
If `piped_ > 0` (bytes wait in the pipe): `splice` pipe -> socket of `piped_` bytes. Else `splice` file (at `file_start + offset`) -> pipe of `min(left, kPipeSize)` bytes. `SPLICE_F_MOVE` both.

#### `uses_fixed_file()`
False for the step "file -> pipe" (the pipe is a normal FD); otherwise asks the base. Only the socket can be a direct descriptor.

#### `prepare_coalesced(sqe)`
Sets `in_flight_ = 0`, then takes up to `kMaxCoalesced` (64) consecutive front items that are `Data` in mode `Coalesced` into `iovecs_`, and issues one `sendmsg`. `in_flight_` is how many writes are in this SQE. (`msg_` and `iovecs_` are members because the kernel reads them later.)

#### `finish(res, flags)`
1. `IORING_CQE_F_MORE`: a zero copy send's first CQE; remember `sent_ = res`, wait for the notification CQE.
2. Notification CQE (`IORING_CQE_F_NOTIF`): use `sent_` as the result.
3. If a zero copy mode got `-ENOMEM` or `-ENOBUFS` (locked-memory budget ran out), change the item to `Normal` mode and retry.
4. `File` item -> `advance_file(res)`, else `advance(res)`.

#### `advance_file(res)`
Error -> `fail`. Step 1 (file -> pipe) with `res > 0`: `piped_ = res`, arm for the pipe -> socket step. If `piped_ == 0` and `res == 0` the file ended early: remove the missing bytes from the budget and shrink `file_size` to the current offset. Step 2: `piped_ -= res`, `offset += res`, budget `remove(res)`. If there is more (`piped_ > 0` or offset < size) arm again and run drain if needed. Else pop the item, close the file if owned, arm for the next item, call the item's callback with the byte count (`done.offset`), then the drain callback. A comment notes the stream may destroy the object inside the callback, so nothing may run after it.

#### `close_file(pending)`
If owned, closes the FD once (clears `file_owned`).

#### `advance(res)`
Error -> `fail`. Else walks `in_flight_` items from the front: an item that is fully covered by `res` is moved to `done` and popped; a partly sent item gets `offset += remaining` and the loop stops (short send, the rest continues). If `res == 0` and nothing finished, pops the front item as done anyway (so the same bytes are not asked again; its callback gets `offset`, which is less than its size). Then `budget_.remove(res)`, arm if more, call callbacks of done items with their `offset`, then drain. Careful: a callback may destroy this object.

#### `fail(error)`
Moves the whole queue out, clears the queue and budget, `piped_ = 0`, closes owned files, and calls every callback with `std::unexpected(error_code(error))`. The rest of the queue cannot be sent after a failure (the order would break).

#### `discard(res, flags)`
Last CQE of a stopped operation: if no longer armed, `fail(ECANCELED)` so callbacks hear about it and the data can be freed.

### `src/net/udp/recv_operation.cpp` — receiving datagrams (RecvOperation)

#### `RecvOperation::RecvOperation(loop, fd, mode)`
Zeros `msg_` and `from_`; sets `msg_namelen = sizeof(from_)`. In Single mode points `msg_name` at `from_` (the kernel fills the address there); in Multishot the address is written inside the buffer, so only the size is needed.

#### `prepare(sqe)`
`recvmsg_multishot` or `recvmsg`, with buffer select from the loop's group.

#### `finish(res, flags)`
`-ENOBUFS` -> `wait_for_buffer()`. Other errors are delivered. A multishot recv goes on after them: a port has no connection that an error could end, so it arms again after `kRetryDelay` (100 ms), and the packets that came meanwhile wait in the socket. Only `EBADF`, `ENOTSOCK` and `ECANCELED` are the end. Else decodes with `decode_multishot` or `decode_single`, re-arms a multishot that ended, delivers the `Datagram`. (Unlike TCP: no pause, and an empty datagram of 0 bytes is still a datagram, not "closed".)

#### `decode_multishot(res, id, flags)`
In multishot the buffer starts with a header (`io_uring_recvmsg_out`), then the address, then the payload. Validates with `io_uring_recvmsg_validate`, finds the payload pointer, copies the address into a `sockaddr_in6` (at most its size), and takes the buffer with an offset and payload length so the `Buffer` shows only the payload. `truncated` is `MSG_TRUNC` in the header flags. (The validate result is not checked for null; unclear: what happens if the header is invalid.)

#### `decode_single(res, id, flags)`
Payload only is in the buffer; the address is in `from_`, flags in `msg_.msg_flags`.

### `src/net/udp/send_operation.cpp` — queue of UDP sends (SendOperation)

Like `WriteOperation` but each item is a whole packet with a destination `Address`. One SQE at a time.

#### `SendOperation::SendOperation(loop, fd)`
`sent_ = 0`.

#### `send(string_view, owner, to, callback, mode)` and `send(WriteBuffer, to, callback, mode)`
Push an item (with a copy of the address), `budget_.add(size)`, and arm if idle. The second keeps the pool buffer as `write_owner`.

#### `budget()`
Reference to the counter.

#### `prepare(sqe)`
Looks at the front item. `ZctxFixed` with a registered index: `send_zc_fixed` plus `send_set_addr`; otherwise falls through to `Zctx`: `send_zc` + `send_set_addr`. `Normal` and `Coalesced` (coalescing is only for TCP, so it means normal here): `sendto`.

#### `finish(res, flags)`
Same zero copy rules as TCP: `F_MORE` remember, `F_NOTIF` use the remembered result, `-ENOMEM`/`-ENOBUFS` fall back to `Normal` and retry. Then `advance(res)`.

#### `advance(res)`
Pops the front item (always, success or failure: "a failed packet does not affect the next ones"), `budget_.remove(size)`, arms for the next, calls the callback with bytes sent or the error, then drain. The callback may destroy the object.

#### `discard(res, flags)`
If not armed: fail every queued item with `ECANCELED`, clear the queue and the budget.

### `src/net/udp/udp_socket.cpp` — UDP socket (UdpSocket)

#### `UdpSocket::bind(loop, port, options)` and `bind(loop, ip, port, options)`
Like `Listener::listen`; call `open` with `Address::any` or a given address. Throws on failure. Callers: link server, webtransport server, gossip (Ansekai).

#### `UdpSocket::open(loop, address, options)` (private static)
Creates `SOCK_DGRAM | SOCK_CLOEXEC`, `IPV6_V6ONLY` for IPv6 (true unless Dual), `SO_REUSEPORT` if `Shared`, `bind`. Throws `std::system_error`.

#### `UdpSocket::~UdpSocket()`
`close()`.

#### `UdpSocket::on_recv(callback, mode)`
Throws `EBADF` (closed), `EALREADY` (active), and `ENOTSUP` when mode is Multishot and the loop's `buffer_mode` is `Incremental` (multishot needs its header at the start of a buffer). Creates `CallbackRecv`, arms.

#### `UdpSocket::send_to(...)` (3 overloads)
`string_view` (caller keeps data alive), `Buffer` (received buffer), `WriteBuffer` (pool buffer). Each calls `send_operation("send_to")` and queues. Default mode `Normal`.

#### `UdpSocket::send_operation(name)` (private)
Throws `EBADF` if closed; creates `SendOperation` on first use.

#### `pending_bytes()`, `writable()`, `set_write_limits()`, `on_drain()`
Same as in `Stream`.

#### `UdpSocket::close()`
`queued` if recv or send is armed. Stops both. If queued, and loop and FD exist: `loop_->close_fd(release_fd())`; else `Socket::close()`. No reset or fixed-file logic here (UDP sockets are normal FDs).

#### `UdpSocket::proto()`
`Protocol::Udp`.

## Settings, constants and limits

| Name | Value | Meaning |
|---|---|---|
| `kHeapClass` (write_pool.cpp) | -1 | Size-class number for heap memory |
| `kWriteSmallSize` / `Medium` / `Large` | 4 KiB / 64 KiB / 1 MiB | Slot sizes of the write pool (options.hpp) |
| `kDefaultWriteSmallCount` / `Medium` / `Large` | 256 / 32 / 4 | Default slots per class |
| `kDefaultWriteOverflowLimit` | 64 MiB | Max heap memory for write buffers when slots run out |
| `kDefaultHighWater` / `kDefaultLowWater` | 1 MiB / 256 KiB | Queue limits for `writable()` / `on_drain` |
| `kDefaultBacklog` | 4096 | Listen queue (kernel caps it by `net.core.somaxconn`) |
| `kDefaultKeepAliveIdle` / `Interval` / `Count` | 60 s / 10 s / 5 | TCP keep alive, only when `KeepAliveMode::On` |
| `kRetryDelay` (accept) | 100 ms | Wait after EMFILE/ENFILE/ENOBUFS/ENOMEM |
| `kRetryDelay` (UDP recv) | 100 ms | Wait of a multishot recv after an error |
| `kPipeSize` | 1 MiB | Pipe size and step size of `send_file` |
| `kMaxCoalesced` | 64 | Max writes in one coalesced `sendmsg` |
| `OpenOptions` defaults | read true, rest false, permissions 0644 | File open |
| `kMaxStep` | 0x7ffff000 bytes | Most bytes of one read, write or send step |
| `make_directory` default permissions | 0755 | |
| `WriteMode` | Normal, Zctx, ZctxFixed, Coalesced | Copy / zero copy / zero copy from registered memory / one sendmsg for many (TCP only) |
| `LoopOptions::file_mode` | Normal / Fixed | Fixed makes accepted streams direct descriptors |
| `LoopOptions::buffer_mode` | Fixed / Incremental | Incremental forbids UDP multishot recv |
| `LoopOptions::registered_buffers` | false | Needed for `ZctxFixed` to use `send_zc_fixed` |

## Things that bite

- Memory handed to `write`, `send_to`, `File::read`, `File::write(string_view)` must stay alive until the callback. Use `WriteBuffer` or `Buffer` overloads to let the operation keep it.
- `WriteBuffer` must die before its loop (the pool). The pool does not check double release.
- `WritePool::allocate` can return `std::nullopt` when slots and the 64 MiB overflow limit are full. A buffer's capacity may be bigger than what you asked for.
- Write callbacks can destroy the stream or socket. That is why `advance`, `advance_file`, `fail` and `deliver` do all their own bookkeeping first, call the callbacks, and touch nothing afterwards. Keep this order when you edit them.
- A TCP write fails as a whole queue: after an error `fail()` rejects everything queued. UDP failures are per packet.
- Short sends are normal; `advance` resumes from `offset`. A write callback may report fewer bytes than the data size when `res == 0` pops an item.
- Pause: `on_recv` throws `EALREADY` while paused, use `resume_recv`. An already delivered result can still reach you after `pause_recv`.
- `Stream::close` ordering: stop operations first, then close the FD (through the loop if something was in the kernel). Closing first could let a new socket reuse the FD number and receive old requests.
- Zero copy sends keep their pages in the socket; closing during one sends a RST on purpose.
- `Listener` and `UdpSocket::open` throw `std::system_error`; the other calls report errors through callbacks.
- File calls on a path are kept alive by the loop (`retire`), so they run even if you drop everything; file calls on a `File` are stopped when the `File` is destroyed (their callbacks are not called, see `~File`).
- `Address(const sockaddr*, socklen_t)` trusts the kernel; the family is not checked.
- UDP multishot recv cannot be used with `BufferMode::Incremental` (throws `ENOTSUP`).
- `send_file(path)` reads the size once at the start.

## How to change it

1. Add a new write size class: add the constant and count in `include/tsunagi/core/options.hpp` (and the count in `LoopOptions`), add it to `region_size` and to the `classes_` and `counts` lists in the `WritePool` constructor in `src/core/write_pool.cpp`. `allocate` walks `classes_` in order, so keep them from small to large.
2. Add a new file call (for example `truncate`): add a `Kind` value and a prepare case in `FileOperation::prepare` (`src/fs/file.cpp`), decode the result in `FileOperation::finish` (the "everything else" branch already gives a `DoneResult`), then add a public function like `tsunagi::fs::remove` that builds the operation and calls `start_path`; declare it in `include/tsunagi/fs/file.hpp`.
3. Add a new write mode: add it to `WriteMode` in `include/tsunagi/net/socket.hpp`, then add the case in `WriteOperation::prepare` and `SendOperation::prepare`. Check `zero_copy` handling in both `finish` functions, and `zero_copy_in_flight`.
4. Add a new socket option for listeners: add the field in `ListenOptions` (`include/tsunagi/net/options.hpp`) and a `set_option(...)` line in `Listener::open`. Do the same with `BindOptions` and `UdpSocket::open` for UDP.
5. Add a new TCP queue item kind: extend `Kind` and `PendingWrite` in `write_operation.hpp`, add a public `enqueue` wrapper like `shutdown`, a case in `prepare`, and handle its result in `finish`/`advance`; also make sure `fail` and the destructor free what it owns.
