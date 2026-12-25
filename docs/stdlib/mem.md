# `mem`

Source: `stdlib/mem.hy`. **Always linked** into every compiled program — you don't
`include { mem, }` yourself; the compiler unconditionally emits calls to the functions
below for every `new` expression.

Objects made with `new` now come from the collected heap (`gc_alloc`) and may outlive their function; the arena below is still used by closures on the stack path and for compatibility. This is the arena allocator that used to back `new`. Every non-`naked` function gets a hidden
`__arena__` local (a single pointer-sized slot) that the compiler threads through
`arena_init`/`arena_alloc`/`arena_free` automatically (`compiler/lower.c`) — user code
never calls these directly.

| Function | Signature | Description |
|---|---|---|
| `arena_init` | `naked void arena_init(usize slot)` | Allocates the arena's first block and stores it in `slot`. |
| `arena_alloc` | `naked usize arena_alloc(usize slot, usize size)` | Bump-allocates `size` bytes (8-byte aligned) from the arena at `slot`, grabbing a new, chained block if the current one is full. |
| `arena_free` | `naked void arena_free(usize slot)` | Frees every block in the arena's chain. |

All three are `naked`: a non-`naked` function gets its own arena via a call to
`arena_init`, so if `arena_init` itself weren't `naked`, calling it would try to set up
an arena for itself first — infinite recursion before anything is initialized.

Each arena block is a raw byte layout with no struct type (deliberately — `new` and
classes are exactly what this file has to work without):

```
[0..8)   next block pointer (0 = none; oldest-to-newest linked list)
[8..16)  bytes used so far in this block's data area
[16..24) capacity of this block's data area
[24..)   data
```

Blocks are allocated in units of at least 65536 bytes (`ARENA_BLOCK_SIZE`), or larger
if a single allocation needs more than that. `mem.hy` deliberately does not
`include platform.linux_x86_64` and share its `raw_alloc`/`raw_free`: it's compiled
standalone and always linked into every program, same as user code (which
independently includes `platform.linux_x86_64` too) — two translation units both
defining `raw_alloc`/`raw_free` would collide at link time. Instead it has its own
private `mmap`/`munmap` wrapper with the Linux/x86-64 syscall numbers inlined directly
(`9` = `mmap`, `11` = `munmap`) — the one deliberate exception to "no raw syscall
numbers outside `platform.*`" in this codebase.

## Garbage-collected heap

`mem.hy` also holds the allocator behind everything that can outlive a function: array
headers and data, strings, closure records, `Error` values, `multi` boxes, arena blocks
and `raw_alloc` buffers all come from `gc_alloc(size, noscan)`. The compiler frees what
it can prove dead at its last use (`hylian_array_free`); the collector reclaims the rest,
so strings, arrays of arrays, objects or globals holding arrays, closure environments and
reference cycles do not leak.

It is a conservative, non-moving mark-sweep collector: any aligned word on the stack, in
a callee-saved register or in writable static data that points into a live block keeps
that block (and what it points to) alive. No type information is needed and nothing is
ever moved, so raw pointers in `unsafe` code and interior pointers (a closure value is its
record's address + 1) stay valid. Strings are allocated `noscan`, so their bytes are
never searched.

A collection runs only after at least 32 MiB (or as much as was live after the last one)
has been allocated, so a small program never collects. Roots come from
`/proc/self/maps`; if that cannot be read nothing is collected and the heap just grows.
It is **not thread safe**: a program that starts threads must not allocate from two.

| Function | Description |
|---|---|
| `gc_alloc(size, noscan)` | Zeroed block of at least `size` bytes. `noscan = 1` for data that holds no pointers. |
| `gc_free(ptr)` | Hand a block back at once. Anything that is not a block start is ignored. |

Layout: one reserved region (address space only) split into 4 KiB pages; blocks up to 2048
bytes live in 64 KiB spans of 24 size classes with free lists, larger ones take whole pages.
A page table and per-span metadata (alloc/mark bitmaps) sit outside the region.

Testing aids (read from the environment when the program starts):

- `HYLIAN_GC_STRESS=N` collects after every `N` bytes allocated.
- `HYLIAN_GC_POISON=1` fills freed blocks with a non-canonical address, so a pointer used
  after its block was freed faults instead of working by luck.

`tests/gc_test.sh` runs programs that allocate far more than the process may keep and
checks peak memory, then re-runs them and `tests/opt` under stress.

The compiler also writes a stored value as wide as the pointer's target (`*uint8` stores one
byte); before, a literal stored through a `*uint8` wrote eight.
