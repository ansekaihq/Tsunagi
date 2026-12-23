# Changelog

## Unreleased

- Files: one read or write can be longer than 4 GB. The length went to the kernel in 32 bits and such a call failed; every step takes at most 2 GB now and the next one goes on behind it. A write on a stream does the same.
- Files: `OpenOptions` has `no_follow`, an open with it fails when the path itself is a symlink.
