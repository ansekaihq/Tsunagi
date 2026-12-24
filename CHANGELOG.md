# Changelog

## Unreleased

- UDP: a multishot `on_recv` goes on after an error. The callback gets it, and the socket receives again 100 ms later; before that one error, like of a machine where nobody listens, was the last thing it heard. Calling `on_recv` again after an error throws `EALREADY` now.
- Files: one read or write can be longer than 4 GB. The length went to the kernel in 32 bits and such a call failed; every step takes at most 2 GB now and the next one goes on behind it. A write on a stream does the same.
- Files: `OpenOptions` has `no_follow`, an open with it fails when the path itself is a symlink.
