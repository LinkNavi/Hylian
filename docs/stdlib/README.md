# Standard Library

`stdlib/` is a flat, syscall-based tree — not a `std.*`-namespaced set. Each page here
covers one module, addressed by the dotted include path shown in its title (see
[Modules and Includes](../language/modules.md) for how a dotted path like `os.fs`
resolves to `stdlib/os/fs.hy` on disk).

| Include path | Description |
|---|---|
| [`io`](io.md) | Console output/input |
| [`string`](string.md) | String manipulation |
| [`mem`](mem.md) | The arena allocator backing `new` — always linked |
| [`runtime`](runtime.md) | Builtins behind the `print`/`println` syntax — always linked |
| [`math`](math.md) | Integer and float math (`min`, `sqrt`, `sin`, `pow`, ...) |
| [`slices`](slices.md) | Sort, search and reverse arrays |
| [`rand`](rand.md) | Random numbers and shuffling |
| [`os.env`](os.env.md) | Environment variables |
| [`assert`](assert.md) | `assert`, `assert_eq` — exit with a message on failure |
| [`bytes`](bytes.md) | Length-carrying byte buffers (binary-safe), growable `Buffer` |
| [`map`](map.md) | String-keyed hash map |
| [`net`](net.md) | Raw IPv4 TCP/UDP sockets |
| [`dns`](dns.md) | Hostname → IPv4 resolver (`/etc/hosts` + UDP DNS) |
| [`http`](http.md) | HTTP/1.1 client (plain `http://`) |
| [`https`](https.md) | HTTP client over TLS + scheme-agnostic `fetch` |
| [`tls`](tls.md) | Verified TLS client connections (system OpenSSL) |
| [`inflate`](inflate.md) | DEFLATE / gzip decompression |
| [`tar`](tar.md) | tar reader / safe extractor |
| [`time`](time.md) | Wall-clock time and sleep |
| [`os.exec`](os.exec.md) | Process creation and control |
| [`os.fs`](os.fs.md) | Filesystem operations |
| [`os.mount`](os.mount.md) | Mounting and power control |
| [`os.user`](os.user.md) | User/group identity |
| [`platform.linux_x86_64`](platform.linux_x86_64.md) | Syscall numbers, flag constants, `raw_alloc`/`raw_free` |
