# Tsunagi guide

Turkish: [README.tr.md](README.tr.md).

This is the reading guide of Tsunagi: the network and file engine of Ansekai: a static C++23 library on Linux `io_uring`. It knows nothing about HTTP or games. Each module has a folder with an index page (`README.md`) and part files that explain every symbol in plain words, in English (`en/`) and in Turkish (`tr/`). The system-level view of each module is in its `ARCHITECTURE.md` file.

## Modules

### Modules

| Module | English | Türkçe | Architecture | What it is |
|---|---|---|---|---|
| `tsunagi-core` | [en](en/tsunagi-core/README.md) | [tr](tr/tsunagi-core/README.md) | [EN](../src/ARCHITECTURE.md) / [TR](../src/ARCHITECTURE.tr.md) | The io_uring loop, sockets, streams and files. |
| `tsunagi-tests` | [en](en/tsunagi-tests/README.md) | [tr](tr/tsunagi-tests/README.md) | [EN](../tests/ARCHITECTURE.md) / [TR](../tests/ARCHITECTURE.tr.md) | One program per test, run one at a time. |

## Reading order

1. `tsunagi-core`: start here.
2. `tsunagi-tests`.
Then read the root README and `CONTRIBUTING.md` before the first change.

## Contributing

To change something, read [CONTRIBUTING.md](../CONTRIBUTING.md) first; it also says how to keep this guide up to date.
