# Contributing to Tsunagi

Turkish: [CONTRIBUTING.tr.md](CONTRIBUTING.tr.md). Thank you for helping.

This repo is the network and file engine of Ansekai: a static C++23 library on Linux `io_uring`. It knows nothing about HTTP or games.

Tsunagi is Apache 2.0, see `LICENSE` and `NOTICE`. Sign the CLA of Ansekai in your first pull request, see [CLA.md](https://github.com/ansekaihq/Ansekai/blob/main/CLA.md).

## Setup

Linux with `io_uring`, a C++23 compiler, CMake and liburing. The rings take from the same `ulimit -l`.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```
`-DTSUNAGI_SANITIZE=ON` builds with the address and undefined behavior sanitizers.

## Test

```sh
ctest --test-dir build --output-on-failure
```
Each test is one program and they run one at a time. Run the suite once with `-DTSUNAGI_SANITIZE=ON` before a change to the loop or the buffers.

## Code style

The rules are in `me/STYLE.MD` (Turkish table): types `PascalCase`, functions and variables `snake_case`, members `snake_case_` with a trailing underscore, `enum class` values `PascalCase`, namespaces lowercase (`tsunagi`, `tsunagi::detail`), constants `kPascalCase`, macros `UPPER_CASE` (`TSUNAGI_ASSERT`). Headers include only what they need, the rest goes in the `.cpp`. Comments are plain English sentences that say why. The API is callback based, the design stays ready for coroutines.

## How to add a feature

Public headers in `include/`, code in `src/`, one test program per feature in `tests/` (register it in `CMakeLists.txt`), an example in `examples/` if users should see it. Add a test for each fix, especially for races and closed sockets.

## Commit messages

`me/COMMIT.MD` lists the types: `feat`, `fix`, `perf`, `refactor`, `test`, `docs`, `build`, `ci`, `chore`. The message is `type: what was done`, past tense, lower case. Example: `fix: wrote the wake of a post under its lock so the loop can go as soon as the function ran`. Write the message in English. Commit your change in small steps, one idea in each commit.

## Pull request checklist

- [ ] It builds and the tests above pass (add a test for new behavior or a fix).
- [ ] The style rules above are followed, headers and files include only what they need.
- [ ] A line is added under `Unreleased` in the changelog.
- [ ] The guide page of the module you changed is updated (see below).
- [ ] No version number changed, no tag made.
- [ ] Security impact was thought through, see the [THREAT_MODEL.md](https://github.com/ansekaihq/Ansekai/blob/main/THREAT_MODEL.md) (in the Ansekai repo).
- [ ] The commit messages follow the style above.

## Changelog

This repo has no `CHANGELOG.md` yet. When it gets one, every change adds one line under `## Unreleased` (create that heading at the top if it is missing).

**Never bump a version or make a tag yourself.** Versions are raised by the maintainer, who merges the Unreleased lines into a new version section. Do not edit version numbers in `package.json`, `CMakeLists.txt` or similar files.

## The guide and how to update it

The reading guide of this repo is in `guide/`: an entry page ([guide/README.md](guide/README.md)), one folder per module under `guide/en/<module>/` with a Turkish twin under `guide/tr/<module>/`, and an `ARCHITECTURE.md` / `ARCHITECTURE.tr.md` next to the source of each module. When you change a module, change its guide page and its architecture file in the same pull request, in both languages if you can (say so in the pull request if you write only one). Keep the plain style: what it is, who uses it, where to look, what bites. Check that every relative link still points at a file.

## Security

The threat model is in [THREAT_MODEL.md](https://github.com/ansekaihq/Ansekai/blob/main/THREAT_MODEL.md) (in the Ansekai repo). Report a security problem privately to the email in `SECURITY.md` of the Ansekai repo, not in a public issue.
