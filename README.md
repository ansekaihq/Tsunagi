# Tsunagi

A network and file engine for Linux on io_uring, in C++23. One loop runs on one thread and does TCP, UDP, timers and file work through the ring, so a server makes almost no system calls of its own and copies as little as the kernel lets it. It is the engine under [Ansekai](https://github.com/ansekaihq/Ansekai) and [Kura](https://github.com/ansekaihq/Kura).

The API is callbacks for now. A call starts the work and returns, its callback runs on the loop when the kernel finishes it.

## Use

```cpp
#include "tsunagi/tsunagi.hpp"

#include <unordered_map>

using tsunagi::net::tcp::AcceptResult;
using tsunagi::net::tcp::Listener;
using tsunagi::net::tcp::RecvResult;
using tsunagi::net::tcp::Stream;

// Sends every byte back to its sender
int main()
{
    tsunagi::Loop loop;
    auto listener = Listener::listen(loop, 9000);
    std::unordered_map<int, Stream> streams;

    listener.on_accept([&](AcceptResult result)
    {
        if (!result)
        {
            return;
        }

        int fd = result->fd();
        auto &stream = streams.emplace(fd, std::move(*result)).first->second;

        stream.on_recv([&streams, fd](RecvResult data)
        {
            // The peer closed the connection or it failed
            if (!data || data->empty())
            {
                streams.erase(fd);
                return;
            }

            // The stream keeps the buffer until the kernel sent it, nothing is copied
            streams.at(fd).write(std::move(*data));
        });
    });

    loop.run();
}
```

A loop belongs to the thread that made it. `post()` is the one call that other threads may make, it runs a function on the thread of the loop. A server with more cores runs a loop on each one, `PortMode::Shared` lets their listeners or UDP sockets take the same port and the kernel spreads the connections over them.

`run()` returns when `stop()` is called or nothing is left to wait for.

### TCP

`Listener::listen` accepts in one shot or many. A `Stream` receives into buffers that the kernel picks from a ring the loop gave it, writes in the order of the calls without copying, sends a file or a part of one without reading it, and shuts down or closes. Writes wait in a queue: `set_write_limits` and `on_drain` tell when a slow peer should get no more for a while, and `pause_recv` leaves the bytes of a peer in the kernel so TCP slows it down.

### UDP

`UdpSocket::bind` receives datagrams with the address of their sender and sends them back with `send_to`. A socket goes on receiving after an error, its callback is told. A received buffer can be sent again as it is.

### Timers and files

A `Timer` runs once after a delay or every period, on the loop. `File` reads, writes, syncs and renames through the ring, and a file can borrow an FD that other loops share.

### Modes

`LoopOptions` picks how the loop meets the kernel, each one measured on the examples:

| Option | Does |
| --- | --- |
| `buffer_count`, `buffer_size`, `buffer_mode` | The ring of buffers that receives use, `BufferMode::Incremental` lets small messages share a buffer |
| `write_*_count`, `write_overflow_limit` | Memory for outgoing data, the heap takes over up to a limit when the pool is full |
| `WriteMode::Zctx`, `ZctxFixed`, `Coalesced` | Zero copy sends from the pages of the process, the fixed one from registered buffers; coalesced writes go out in one `sendmsg` |
| `file_mode` | `FileMode::Fixed` keeps streams in a table of the ring, the kernel skips looking up an FD for each operation |
| `huge_page_mode` | Buffers on reserved or transparent huge pages |
| `submit_mode` | `SubmitMode::Sqpoll` lets a kernel thread read the queue, the system calls go away for one CPU |
| `napi_mode`, `busy_poll_us` | `NapiMode::BusyPoll` polls the network card while the loop waits, lower latency for one CPU |
| `cpu` | Pins the thread of the loop |

Rings and registered buffers count against `ulimit -l`.

## Build

It needs Linux, liburing and a compiler with C++23. It is tested on Linux 6.12 and newer.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

A project that uses it adds it with `add_subdirectory` and links `tsunagi`. Examples and tests are only built when Tsunagi is the top project, and link time optimization is left to the project that uses it.

## Examples

| Example | Does |
| --- | --- |
| `examples/hello_http` | Answers every HTTP request with the same text on one loop |
| `examples/multithread_http` | The same on a loop for each core, on one shared port |
| `examples/udp_echo` | Sends every datagram back, a loop for each core |
| `examples/udp_sockperf` | A server for measuring with sockperf |

## Tests

```sh
ctest --test-dir build --output-on-failure
```

Each test is one program and they run one at a time, since the rings take from the same `ulimit -l`. `-DTSUNAGI_SANITIZE=ON` builds with the address and undefined behavior sanitizers.

## Documentation

- [Guide](guide/README.md), Turkish [guide/README.tr.md](guide/README.tr.md): every module, file and function in plain words, next to the `ARCHITECTURE.md` files
- [CONTRIBUTING.md](CONTRIBUTING.md), Turkish [CONTRIBUTING.tr.md](CONTRIBUTING.tr.md): how to change the code and send it
- [Threat model of Ansekai](https://github.com/ansekaihq/Ansekai/blob/main/THREAT_MODEL.md): what is trusted, what is attacked and what stops it

## License

[Apache-2.0](LICENSE), see [NOTICE](NOTICE).
