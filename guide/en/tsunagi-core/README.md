# tsunagi-core: module index

## What this module is

Tsunagi is a network and file engine for Linux, written in C++23. It is a static library called `tsunagi`. It is built on `io_uring`.

`io_uring` is a Linux kernel feature. Your program writes requests into one queue (each request is an SQE, "submission queue entry"). The kernel does the work. The kernel writes the answers into a second queue (each answer is a CQE, "completion queue entry"). Because of this, a server makes very few system calls of its own.

Tsunagi wraps `io_uring` so you can do TCP, UDP, timers and file work with callbacks. You start a job and give a function. The function is called later, on the same thread, with the result.

Tsunagi knows nothing about games. It is only the engine. Words used in this guide:

- **Ansekai**: the game backend platform. It has a main server, nodes, rooms, plugins and game logic. All of that is outside Tsunagi.
- **Tsunagi**: this library, the `io_uring` network engine.
- **Kura**: the object store (a file store). It uses the file part of Tsunagi (`tsunagi::fs`) to read and write files.
- **main / node**: two kinds of Ansekai servers. Tsunagi does not care which one it runs in.
- **Loop**: one thread plus one `io_uring` ring. All Tsunagi objects belong to one Loop.
- **Operation**: one kind of job that waits for the kernel (accept, receive, write, timer, file call).
- **Buffer / WriteBuffer**: a block of memory for received bytes / for bytes you want to send.
- **link, Self packet, world, sync, room, plugin, Kumi**: these are Ansekai words. They do not appear in this module.

## Where it sits in the system

```
Ansekai (backend)         Kura (object store)        examples/ and tests/ of Tsunagi
   http, link, webtransport,    files by id                 small demo servers, test suite
   storage, gossip, worlds
        \                         |                         /
         +------------------------+-------------------------+
                                  v
                    tsunagi (this module): Loop, Timer,
                    tcp::Listener / Stream, udp::UdpSocket, fs::File
                                  v
                    liburing -> Linux kernel (io_uring)
```

- **Who calls it.** In the repo `Ansekai`, the folder `backend/src` includes `tsunagi/` headers (for example `http/server.cpp`, `link/server.cpp`, `webtransport/server.cpp`, `storage/storage.cpp`, `network/gossip.cpp`, `worlds/routes.cpp`). The repo `Kura` includes it in `src/io.cpp`, `src/engine.cpp`, `src/store.cpp`, `src/open.cpp`. Tsunagi's own `examples/` and `tests/` also call it.
- **What it calls.** Only `liburing` (found through `pkg-config`) and the Linux kernel. It has no other dependency.

## How it works in one picture

```
Loop loop(options)        creates the ring, the receive buffers, the write pool, a wake-up eventfd
Listener::listen(...)     opens a TCP server socket
listener.on_accept(cb)    starts an accept operation -> SQE
loop.run()                submit and wait; for every CQE the matching callback runs
cb(stream)  ->  stream.on_recv(cb2)  ->  stream.write(...)
```

Three rules explain most of the design:

1. One Loop belongs to one thread. There are no locks. Only `Loop::post` may be called from another thread.
2. Memory that the kernel is using must stay alive until the callback. So Tsunagi owns the buffers (`Buffer`, `WriteBuffer`) and hands them back when the work is over.
3. An object that is destroyed while the kernel still holds its request is "stopped". The Loop keeps the request alive until its last CQE arrives. The kernel never touches freed memory.

## File table

Every row says where a file is described in detail. The detailed text is in two part files: [part-1](part-1.md) (build file, all public headers, the `core` sources) and [part-2](part-2.md) (write pool, files, address, sockets, TCP, UDP sources). Headers named in part 2 only as declarations are in part 1.

| File (under `Tsunagi/`) | What it holds | Detail |
|---|---|---|
| `CMakeLists.txt` | builds the static library, options, tests and examples | [part-1](part-1.md#tsunagicmakeliststxt--builds-the-library-tsunagi) |
| `include/tsunagi/tsunagi.hpp` | one include for the whole public API | [part-1](part-1.md#tsunagiincludetsunagitsunagihpp--umbrella-header) |
| `include/tsunagi/net/tcp.hpp, net/udp.hpp` | small umbrella headers for TCP and UDP | [part-1](part-1.md#tsunagiincludetsunaginettcphpp-and-netudphpp--small-umbrella-headers) |
| `include/tsunagi/core/options.hpp` | LoopOptions, all tuning enums and defaults | [part-1](part-1.md#tsunagiincludetsunagicoreoptionshpp--all-tuning-knobs-of-a-loop) |
| `include/tsunagi/core/completion.hpp` | base of everything that waits for a CQE | [part-1](part-1.md#tsunagiincludetsunagicorecompletionhpp--base-of-everything-that-waits-for-a-cqe) |
| `include/tsunagi/core/operation.hpp, src/core/operation.cpp` | base class of operations: arm, stop, complete | [part-1](part-1.md#tsunagiincludetsunagicoreoperationhpp-and-srccoreoperationcpp--base-of-all-socketfiletimer-operations) |
| `include/tsunagi/core/callback_operation.hpp` | turns a result into a user callback | [part-1](part-1.md#tsunagiincludetsunagicorecallback_operationhpp--turns-an-operations-results-into-a-callback) |
| `include/tsunagi/core/loop.hpp, src/core/loop.cpp` | the event loop and its ring | [part-1](part-1.md#tsunagiincludetsunagicoreloophpp-and-srccoreloopcpp--the-event-loop) |
| `include/tsunagi/core/page_memory.hpp, src/core/page_memory.cpp` | mmap memory, optionally huge pages | [part-1](part-1.md#tsunagiincludetsunagicorepage_memoryhpp-and-srccorepage_memorycpp--memory-from-mmap) |
| `include/tsunagi/core/buffer.hpp, src/core/buffer.cpp` | a received block of bytes (RAII) | [part-1](part-1.md#tsunagiincludetsunagicorebufferhpp-and-srccorebuffercpp--received-bytes) |
| `include/tsunagi/core/buffer_ring.hpp, src/core/buffer_ring.cpp` | provided buffer ring the kernel picks from | [part-1](part-1.md#tsunagiincludetsunagicorebuffer_ringhpp-and-srccorebuffer_ringcpp--buffers-the-kernel-picks-from) |
| `include/tsunagi/core/buffer_operation.hpp, src/core/buffer_operation.cpp` | base of receive operations, parking | [part-1](part-1.md#tsunagiincludetsunagicorebuffer_operationhpp-and-srccorebuffer_operationcpp--base-of-recv-operations) |
| `include/tsunagi/core/timer.hpp, src/core/timer.cpp` | Timer: after, every, skip or catch up | [part-1](part-1.md#tsunagiincludetsunagicoretimerhpp-and-srccoretimercpp--timers) |
| `include/tsunagi/core/write_budget.hpp, src/core/write_budget.cpp` | counts queued bytes, high and low water | [part-1](part-1.md#tsunagiincludetsunagicorewrite_budgethpp-and-srccorewrite_budgetcpp--counts-queued-bytes) |
| `include/tsunagi/core/write_pool.hpp` | WriteBuffer, WriteStats, WritePool declarations | [part-1](part-1.md#tsunagiincludetsunagicorewrite_poolhpp--memory-for-outgoing-data-class-bodies-of-writebuffer-writestats-writepool-the-pools-cpp-is-not-in-this-part) |
| `src/core/write_pool.cpp` | pool of outgoing memory, heap overflow | [part-2](part-2.md#srccorewrite_poolcpp--memory-for-outgoing-data-writebuffer-writepool) |
| `include/tsunagi/fs/file.hpp` | File, OpenOptions, FileStatus, path calls (header) | [part-1](part-1.md#tsunagiincludetsunagifsfilehpp--files-through-the-ring-header-only-here-srcfsfilecpp-is-not-in-this-part) |
| `src/fs/file.cpp` | file calls through io_uring | [part-2](part-2.md#srcfsfilecpp--files-through-io_uring-file-fileoperation-path-calls) |
| `include/tsunagi/net/socket.hpp` | Socket base class and enums | [part-1](part-1.md#tsunagiincludetsunaginetsockethpp--base-class-and-enums-of-sockets) |
| `include/tsunagi/net/options.hpp` | ListenOptions, BindOptions | [part-1](part-1.md#tsunagiincludetsunaginetoptionshpp--listenbind-options) |
| `include/tsunagi/net/address.hpp` | Address class (header) | [part-1](part-1.md#tsunagiincludetsunaginetaddresshpp--ip-address-plus-port) |
| `src/net/address.cpp` | Address implementation | [part-2](part-2.md#srcnetaddresscpp--ipv4ipv6-address-address) |
| `src/net/socket.cpp` | FD ownership, move, close | [part-2](part-2.md#srcnetsocketcpp--base-class-that-owns-an-fd-socket) |
| `include/tsunagi/net/tcp/accept_operation.hpp` | accept operation (header) | [part-1](part-1.md#tsunagiincludetsunaginettcpaccept_operationhpp--accept-operation-header) |
| `src/net/tcp/accept_operation.cpp` | accepting, retry on EMFILE | [part-2](part-2.md#srcnettcpaccept_operationcpp--accepting-connections-acceptoperation) |
| `include/tsunagi/net/tcp/listener.hpp` | Listener (header) | [part-1](part-1.md#tsunagiincludetsunaginettcplistenerhpp--tcp-listener-header) |
| `src/net/tcp/listener.cpp` | server socket setup | [part-2](part-2.md#srcnettcplistenercpp--tcp-server-socket-listener) |
| `include/tsunagi/net/tcp/recv_operation.hpp` | TCP recv (header) | [part-1](part-1.md#tsunagiincludetsunaginettcprecv_operationhpp--tcp-recv-operation-header) |
| `src/net/tcp/recv_operation.cpp` | TCP receive, pause | [part-2](part-2.md#srcnettcprecv_operationcpp--receiving-bytes-recvoperation) |
| `include/tsunagi/net/tcp/write_operation.hpp` | TCP write queue (header) | [part-1](part-1.md#tsunagiincludetsunaginettcpwrite_operationhpp--tcp-write-queue-header) |
| `src/net/tcp/write_operation.cpp` | TCP write queue, zero copy, coalesce, send_file | [part-2](part-2.md#srcnettcpwrite_operationcpp--queue-of-tcp-writes-writeoperation) |
| `include/tsunagi/net/tcp/stream.hpp` | Stream (header) | [part-1](part-1.md#tsunagiincludetsunaginettcpstreamhpp--tcp-connection-header) |
| `src/net/tcp/stream.cpp` | one TCP connection | [part-2](part-2.md#srcnettcpstreamcpp--one-tcp-connection-stream) |
| `include/tsunagi/net/udp/recv_operation.hpp` | UDP recv (header), Datagram | [part-1](part-1.md#tsunagiincludetsunaginetudprecv_operationhpp--udp-recv-operation-header) |
| `src/net/udp/recv_operation.cpp` | UDP receive, multishot decode | [part-2](part-2.md#srcnetudprecv_operationcpp--receiving-datagrams-recvoperation) |
| `include/tsunagi/net/udp/send_operation.hpp` | UDP send queue (header) | [part-1](part-1.md#tsunagiincludetsunaginetudpsend_operationhpp--udp-send-queue-header) |
| `src/net/udp/send_operation.cpp` | UDP send queue | [part-2](part-2.md#srcnetudpsend_operationcpp--queue-of-udp-sends-sendoperation) |
| `include/tsunagi/net/udp/udp_socket.hpp` | UdpSocket (header) | [part-1](part-1.md#tsunagiincludetsunaginetudpudp_sockethpp--udp-socket-header) |
| `src/net/udp/udp_socket.cpp` | UDP socket | [part-2](part-2.md#srcnetudpudp_socketcpp--udp-socket-udpsocket) |

Not in the table: `README.md` (project overview), `tests/` and `examples/` (see the module `tsunagi-tests`, [README](../tsunagi-tests/README.md)).

## Key concepts

- **SQE and CQE.** A request to the kernel and its answer. `Loop::get_sqe` gives an SQE, `Loop::reap` reads CQEs.
- **Completion.** The base class (`detail::Completion`) of anything that can receive a CQE. The SQE carries the address of the object, so a CQE finds its owner.
- **Operation.** A Completion with `prepare`, `finish` and `discard`. `arm()` puts it in the ring. See [`operation.hpp`](part-1.md#tsunagiincludetsunagicoreoperationhpp-and-srccoreoperationcpp--base-of-all-socketfiletimer-operations).
- **Multishot.** One SQE that produces many CQEs (accept, receive). The flag `IORING_CQE_F_MORE` says more will come.
- **Provided buffers (BufferRing).** The kernel picks a free receive buffer when bytes arrive. See [`buffer_ring.hpp`](part-1.md#tsunagiincludetsunagicorebuffer_ringhpp-and-srccorebuffer_ringcpp--buffers-the-kernel-picks-from).
- **Parking.** If all receive buffers are in use, a receive operation waits ("parks") until a `Buffer` is destroyed.
- **WritePool and WriteBuffer.** One big block of memory cut into 4 KiB, 64 KiB and 1 MiB slots for outgoing data, with a limited heap fallback. See [`write_pool.hpp`](part-1.md#tsunagiincludetsunagicorewrite_poolhpp--memory-for-outgoing-data-class-bodies-of-writebuffer-writestats-writepool-the-pools-cpp-is-not-in-this-part).
- **WriteBudget.** Counts queued bytes. `writable()` and `on_drain` tell you when to slow down for a slow peer.
- **WriteMode.** `Normal` copies, `Zctx` is zero copy, `ZctxFixed` is zero copy from registered memory, `Coalesced` sends many writes in one `sendmsg` (TCP only).
- **Retire and release.** `Loop::retire` keeps a stopped operation alive, `Loop::release` frees it after its last CQE.
- **Direct descriptors (FileMode::Fixed).** Accepted sockets live in a table inside the ring instead of in the process FD table.
- **PortMode::Shared.** `SO_REUSEPORT`: many Loops listen on one port and the kernel spreads the connections.
- **Errors.** Setup calls (`Loop`, `Listener::listen`, `UdpSocket::bind`) throw `std::system_error`. Work that happens later reports through the callback, as a `std::expected`-style result.

## Reading order for a newcomer

1. [part-1](part-1.md) section "What this part is" and "How it works from start to finish". Then [`options.hpp`](part-1.md#tsunagiincludetsunagicoreoptionshpp--all-tuning-knobs-of-a-loop).
2. [`loop.hpp / loop.cpp`](part-1.md#tsunagiincludetsunagicoreloophpp-and-srccoreloopcpp--the-event-loop): the heart. Read `Loop::Loop`, `run`, `wait`, `reap`, `post`.
3. [`operation.hpp`](part-1.md#tsunagiincludetsunagicoreoperationhpp-and-srccoreoperationcpp--base-of-all-socketfiletimer-operations) and [`completion.hpp`](part-1.md#tsunagiincludetsunagicorecompletionhpp--base-of-everything-that-waits-for-a-cqe): how a job is armed, finished and stopped.
4. [`buffer.hpp`](part-1.md#tsunagiincludetsunagicorebufferhpp-and-srccorebuffercpp--received-bytes), [`buffer_ring.hpp`](part-1.md#tsunagiincludetsunagicorebuffer_ringhpp-and-srccorebuffer_ringcpp--buffers-the-kernel-picks-from), [`buffer_operation.hpp`](part-1.md#tsunagiincludetsunagicorebuffer_operationhpp-and-srccorebuffer_operationcpp--base-of-recv-operations): how received bytes arrive and how the memory goes back.
5. [`timer.hpp`](part-1.md#tsunagiincludetsunagicoretimerhpp-and-srccoretimercpp--timers): a small, complete operation. Good practice.
6. [part-2](part-2.md): the write pool ([`write_pool.cpp`](part-2.md#srccorewrite_poolcpp--memory-for-outgoing-data-writebuffer-writepool)) and the budget ([`write_budget.cpp`](part-2.md#srccorewrite_budgetcpp--queue-byte-counter-writebudget)).
7. TCP: [`listener.cpp`](part-2.md#srcnettcplistenercpp--tcp-server-socket-listener), [`stream.cpp`](part-2.md#srcnettcpstreamcpp--one-tcp-connection-stream), then the write queue [`write_operation.cpp`](part-2.md#srcnettcpwrite_operationcpp--queue-of-tcp-writes-writeoperation). This is the hardest file; read it last.
8. UDP: [`udp_socket.cpp`](part-2.md#srcnetudpudp_socketcpp--udp-socket-udpsocket). Files: [`file.cpp`](part-2.md#srcfsfilecpp--files-through-io_uring-file-fileoperation-path-calls).
9. Finally the sections "Things that bite" and "How to change it" at the end of each part, and [ARCHITECTURE.md](../../../src/ARCHITECTURE.md).

Turkish version: [../../tr/tsunagi-core/README.md](../../tr/tsunagi-core/README.md).
