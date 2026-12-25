// mem — arena allocator backing `new` expressions.
//
// Every non-naked function gets a hidden `__arena__` local (a single
// pointer-sized slot) that the compiler threads through arena_init /
// arena_alloc / arena_free automatically (see compiler/lower.c) — user
// code never calls these directly. The slot just holds the address of
// the *current* arena block; arena_alloc bump-allocates from it and,
// when a block fills up, grabs a new (larger) block and chains it.
//
// These three functions must be `naked`: a non-naked function gets its
// own arena via a call to arena_init, so if arena_init itself weren't
// naked, calling it would try to set up an arena for itself first —
// infinite recursion before anything is initialized.
//
// This replaces the old C runtime/std/mem.c now that arena_alloc's
// calling convention (arena pointer + size, both args) is fixed in
// compiler/ir_to_mir.c — previously the pointer arg was silently dropped.
//
// Deliberately does NOT `include platform.linux_x86_64` and share its
// raw_alloc/raw_free: this file is compiled standalone and always linked
// into every program (see linkle.py's __always__ handling), same as
// user code, which independently includes platform.linux_x86_64 too —
// two separate translation units both defining raw_alloc/raw_free would
// collide at link time ("multiple definition"). So this has its own
// tiny private mmap/munmap wrapper instead, with the Linux/x86-64
// syscall numbers inlined directly (9 = mmap, 11 = munmap) — the one
// deliberate exception to "no raw numbers outside platform files",
// justified by needing to stay a self-contained translation unit.

// Block layout (raw bytes — no struct type, since `new`/classes are exactly
// what this file has to work without):
//   [0..8)   next block pointer (0 = none, oldest-to-newest linked list)
//   [8..16)  bytes used so far in this block's data area
//   [16..24) capacity of this block's data area
//   [24..)   data
static int ARENA_HEADER_SIZE = 24;
static int ARENA_BLOCK_SIZE  = 65512;      // + the 24-byte header = exactly 16 pages

// Recycled standard-size blocks. Every function that uses `new` gets an arena
// and frees it on return, so without a pool each such call cost an mmap and a
// munmap (microseconds); with it, the steady state is a few loads and stores.
// A block goes back to the pool zeroed, because fresh mmap memory is zero and
// `new` objects have always started out that way.
static usize ARENA_POOL = 0;        // singly linked through each block's `next` word
static int   ARENA_POOL_COUNT = 0;
static int   ARENA_POOL_MAX = 64;   // 4 MiB of standing memory at most

// Backing arena for `multi` values (see hylian_multi_alloc at the bottom of
// this file). It lives here rather than in its own always-linked module so it
// can reuse the block machinery above instead of duplicating it.
static usize MULTI_ARENA = 0;

usize _mem_raw_alloc(int size) {
    return gc_alloc(size, 0);
}

void _mem_raw_free(usize ptr, int size) {
    gc_free(ptr);
}

usize _arena_new_block(usize min_size) {
    if (min_size <= cast<usize>(ARENA_BLOCK_SIZE) && ARENA_POOL != cast<usize>(0)) {
        usize b = ARENA_POOL;
        unsafe {
            ARENA_POOL = *cast<*usize>(b);
            *cast<*usize>(b) = cast<usize>(0);
        }
        ARENA_POOL_COUNT = ARENA_POOL_COUNT - 1;
        return b;
    }
    usize sz = min_size;
    if (sz < cast<usize>(ARENA_BLOCK_SIZE)) {
        sz = cast<usize>(ARENA_BLOCK_SIZE);
    }
    usize total = sz + cast<usize>(ARENA_HEADER_SIZE);
    usize block = _mem_raw_alloc(cast<int>(total));

    unsafe {
        *cast<*usize>(block) = cast<usize>(0);
        *cast<*usize>(block + cast<usize>(8)) = cast<usize>(0);
        *cast<*usize>(block + cast<usize>(16)) = sz;
    }
    return block;
}

// The first block is mapped lazily by arena_alloc, so a function that owns an
// arena but never reaches an allocation pays for a store, not an mmap.
void arena_init(usize slot) {
    unsafe {
        *cast<*usize>(slot) = cast<usize>(0);
    }
}

usize arena_alloc(usize slot, usize size) {
    usize aligned = ((size + cast<usize>(7)) / cast<usize>(8)) * cast<usize>(8);

    usize block;
    unsafe {
        block = *cast<*usize>(slot);
    }
    if (block == cast<usize>(0)) {
        block = _arena_new_block(aligned);
        unsafe {
            *cast<*usize>(slot) = block;
        }
    }

    usize used;
    usize cap;
    unsafe {
        used = *cast<*usize>(block + cast<usize>(8));
        cap  = *cast<*usize>(block + cast<usize>(16));
    }

    if (used + aligned > cap) {
        usize new_block = _arena_new_block(aligned);
        unsafe {
            *cast<*usize>(new_block) = block;
        }
        block = new_block;
        used = cast<usize>(0);
        unsafe {
            *cast<*usize>(slot) = block;
        }
    }

    usize ptr = block + cast<usize>(ARENA_HEADER_SIZE) + used;
    usize new_used = used + aligned;
    unsafe {
        *cast<*usize>(block + cast<usize>(8)) = new_used;
    }
    return ptr;
}

// hylian_multi_alloc: box one `multi<A | B | ...>` value.
//
// Called directly by the compiler, never by user code: a `multi` variable
// declaration lowers to IR_MULTI_ALLOC, which becomes a call to exactly this
// name (see compiler/ir_to_mir.c). Until this existed there was no definition
// of it anywhere in the tree, so every program that declared a multi failed at
// link time with "undefined reference to hylian_multi_alloc" — the feature
// parsed, typechecked and generated code, and then couldn't be linked.
//
// The layout is two 8-byte words and is fixed by the compiler side:
//   [0..8)   tag   — index into the multi's declared type list
//   [8..16)  value — the payload, or a pointer to it for non-scalars
// IR_MULTI_TAG and IR_MULTI_VALUE load from exactly those two offsets, so this
// layout can't be changed on one side alone.
//
// Storage comes from a private, process-lifetime arena rather than the
// caller's per-function one: a multi routinely outlives the function that
// created it (that's the point of returning one), and the caller's arena is
// freed on return. Nothing frees MULTI_ARENA — multis leak by design for now,
// which is a real limitation but a predictable one, and far better than the
// use-after-free that arena-allocating them would produce.
usize hylian_multi_alloc(usize tag, usize value) {
    usize p = gc_alloc(16, 0);
    unsafe {
        *cast<*usize>(p) = tag;
        *cast<*usize>(p + cast<usize>(8)) = value;
    }
    return p;
}

// ── Closures ─────────────────────────────────────────────────────────────────
//
// A closure that escapes its function lives here: the same process-lifetime
// arena as multis and Errors (it must outlive the creator's own arena), so it
// leaks by design. A typed fn value is either a bare code address or a closure
// record's address + 1 (the record is 8-aligned, code is 16-aligned); a record
// is {code, captured words...}. The caller of a closure parks the record's
// address in CLO_ENV just before the call and the closure's prologue reads it
// back first thing, so nothing runs in between.
static usize CLO_ENV = 0;

usize hylian_closure_alloc(usize size) {
    return gc_alloc(cast<int>(size), 0);
}

void hylian_clo_set(usize env) {
    CLO_ENV = env;
}

usize hylian_clo_get() {
    return CLO_ENV;
}

// ── Error values ─────────────────────────────────────────────────────────────
//
// `Err("boom")` lowers to a call to hylian_make_err, and `e.message()` to a
// call to Error_message. Neither had a definition anywhere, so ANY program
// using the Error type failed to link — which made the language's whole error
// story unusable despite `Error?` return types parsing and typechecking fine.
//
// An Error is deliberately just one word: a pointer to its NUL-terminated
// message. `nil` (a null pointer) is the no-error value, which is why
// `if (e != nil)` is the idiomatic check and why no tag byte is needed.
//
// Allocated from the same process-lifetime arena as multi values: an Error is
// routinely returned upwards out of the function that created it, so it cannot
// live in that function's own arena, which is freed on return.
usize hylian_make_err(usize msg_ptr, usize code) {
    // two words: the message pointer, then the integer code (`Err("msg", 42)`;
    // plain `Err("msg")` has code 0)
    usize e = gc_alloc(16, 0);
    unsafe {
        *cast<*usize>(e) = msg_ptr;
        *cast<*usize>(e + cast<usize>(8)) = code;
    }
    return e;
}

// Error_code: the integer code an Error carries (0 for a nil Error).
usize Error_code(usize err) {
    if (err == cast<usize>(0)) { return cast<usize>(0); }
    usize code;
    unsafe {
        code = *cast<*usize>(err + cast<usize>(8));
    }
    return code;
}

// Error_message: the message an Error carries. Returns nil for a nil Error
// rather than dereferencing it, so `e.message()` on a success value is safe.
usize Error_message(usize err) {
    if (err == cast<usize>(0)) { return cast<usize>(0); }
    usize msg;
    unsafe {
        msg = *cast<*usize>(err);
    }
    return msg;
}

void arena_free(usize slot) {
    usize block;
    unsafe {
        block = *cast<*usize>(slot);
    }

    while (block != cast<usize>(0)) {
        usize next;
        usize cap;
        unsafe {
            next = *cast<*usize>(block);
            cap  = *cast<*usize>(block + cast<usize>(16));
        }
        if (cap == cast<usize>(ARENA_BLOCK_SIZE) && ARENA_POOL_COUNT < ARENA_POOL_MAX) {
            // recycle: clear what was used, reset the header, push on the pool
            usize used;
            unsafe {
                used = *cast<*usize>(block + cast<usize>(8));
            }
            usize off = cast<usize>(ARENA_HEADER_SIZE);
            usize end = off + used;
            while (off < end) {
                unsafe {
                    *cast<*usize>(block + off) = cast<usize>(0);
                }
                off = off + cast<usize>(8);
            }
            unsafe {
                *cast<*usize>(block + cast<usize>(8)) = cast<usize>(0);
                *cast<*usize>(block) = ARENA_POOL;
            }
            ARENA_POOL = block;
            ARENA_POOL_COUNT = ARENA_POOL_COUNT + 1;
        } else {
            _mem_raw_free(block, cast<int>(cap + cast<usize>(ARENA_HEADER_SIZE)));
        }
        block = next;
    }

    unsafe {
        *cast<*usize>(slot) = cast<usize>(0);
    }
}

// ════════════════════════════════════════════════════════════════════════════
//  Garbage-collected heap
// ════════════════════════════════════════════════════════════════════════════
//
// Everything that is allocated at run time and can outlive a function - array headers and
// data, strings, closure records, Errors, multis, arena blocks, raw_alloc buffers - comes from
// gc_alloc. The compiler frees what it can prove dead (hylian_array_free at the last use);
// this collector reclaims the rest, so nothing leaks: strings, arrays of arrays, objects and
// globals holding arrays, closure environments, cycles.
//
// It is a conservative, non-moving mark-sweep collector. "Conservative" means any aligned word
// on the stack, in a register or in static data that points into a live block keeps that block
// (and everything it points to) alive; nothing about types is needed, and nothing is ever moved,
// so raw pointers in unsafe code and interior pointers (a closure is its record's address + 1)
// stay valid. It runs only after a good amount has been allocated since the last collection, so
// a program that allocates little never collects.
//
// Layout. One big region is reserved up front (address space only; nothing is committed until
// touched) and carved in 4 KiB pages:
//   small objects (<= 2048 bytes)  64 KiB spans, one size class each, 24 classes, free lists
//   large objects                  a run of whole pages
// A page table (8 bytes per page) says what each page is, and every span has a metadata block
// with alloc/mark bitmaps. "Noscan" blocks (strings) are never searched for pointers.
// Free objects are not tracked with a bit: the allocation bitmap is rebuilt at the start of
// each collection by walking the free lists.
//
// Page table entry, low 3 bits = kind: 0 free, 1 span page (rest/256 = first page of the span),
// 2 large start (rest/256 = page count, 8 = marked, 16 = noscan), 3 large continuation
// (rest/256 = first page), 4 span start (rest/256 = metadata address).
// Metadata: [0] object size [8] object count [16] noscan [24] class [40] span base,
// the alloc bitmap at +64 (512 bytes) and the mark bitmap at +576 (512 bytes).
//
// Roots: every writable mapping in /proc/self/maps except this heap's own tables, with the
// stack scanned from the current stack pointer, plus the callee-saved registers. If /proc
// cannot be read nothing is collected (the heap just grows).
//
// HYLIAN_GC_STRESS=N in the environment collects after every N bytes allocated (for testing).
// Not thread safe: a program that starts threads must not allocate from two of them.

static int GC_BASE = 0;        // start of the reserved region
static int GC_LIMIT = 0;       // end of the reserved region
static int GC_TOP = 0;         // addresses at or above this have never been handed out
static int GC_PT = 0;          // page table
static int GC_PT_BYTES = 0;
static int GC_META_BASE = 0;
static int GC_META_BYTES = 0;
static int GC_META_CUR = 0;
static int GC_META_FREE = 0;   // recycled metadata blocks, linked through word 0
static int GC_FL = 0;          // free-list heads: 48 words, index class * 2 + noscan
static int GC_RUNS = 0;        // free page runs: pairs (address, page count), sorted
static int GC_NRUNS = 0;
static int GC_MS = 0;          // mark stack: pairs (address, length)
static int GC_MS_N = 0;
static int GC_MS_CAP = 0;
static int GC_MAPBUF = 0;
static int GC_REGS = 0;        // callee-saved register spill area
static int GC_OWN = 0;         // this collector's own ranges (not roots)
static int GC_STATE = 0;       // 0 not started, 1 ready, 2 unavailable (plain mmap fallback)
static int GC_BUSY = 0;
static int GC_ALLOCD = 0;      // bytes allocated since the last collection
static int GC_THRESH = 33554432;
static int GC_MIN_THRESH = 33554432;
static int GC_LIVE = 0;        // bytes live after the last collection
static int GC_COLLECTIONS = 0;
static int GC_POISON = 0;      // HYLIAN_GC_POISON=1: fill freed blocks with a bad pointer (for testing)

static int GC_MAX_RUNS = 65536;
static int GC_MAPBUF_BYTES = 1048576;
static int GC_META_SIZE = 1088;

int _gc_ld(int a) {
    int v;
    unsafe { v = *cast<*int>(a); }
    return v;
}

void _gc_st(int a, int v) {
    unsafe { *cast<*int>(a) = v; }
}

int _gc_ld8(int a) {
    uint8 b;
    unsafe { b = *cast<*uint8>(a); }
    return cast<int>(b);
}

// spill the callee-saved registers into the buffer in rdi
naked void _gc_spill(int buf) {
    asm{
        mov [rdi], rbx
        mov [rdi+8], rbp
        mov [rdi+16], r12
        mov [rdi+24], r13
        mov [rdi+32], r14
        mov [rdi+40], r15
        ret
    }
}

// the stack pointer as it is in the caller of this function
naked int _gc_sp() {
    asm{
        lea rax, [rsp+8]
        ret
    }
}

int _gc_cls(int sz) {
    if (sz <= 128) { return (sz + 15) / 16 - 1; }
    if (sz <= 256) { return 8 + (sz - 128 + 31) / 32 - 1; }
    if (sz <= 512) { return 12 + (sz - 256 + 63) / 64 - 1; }
    if (sz <= 1024) { return 16 + (sz - 512 + 127) / 128 - 1; }
    return 20 + (sz - 1024 + 255) / 256 - 1;
}

int _gc_csize(int c) {
    if (c < 8) { return (c + 1) * 16; }
    if (c < 12) { return 128 + (c - 7) * 32; }
    if (c < 16) { return 256 + (c - 11) * 64; }
    if (c < 20) { return 512 + (c - 15) * 128; }
    return 1024 + (c - 19) * 256;
}

// anonymous read/write mapping that is not charged until touched (PRIVATE|ANONYMOUS|NORESERVE)
int _gc_map(int size) {
    return syscall(9, 0, size, 3, 16418, -1, 0);
}

// the integer value of NAME=N in the environment, or -1
int _gc_env_int(usize name, int namelen) {
    int fd = syscall(2, cast<int>(cast<usize>("/proc/self/environ")), 0);
    if (fd < 0) { return 0 - 1; }
    int n = syscall(0, fd, GC_MAPBUF, 65536);
    syscall(3, fd);
    if (n <= 0) { return 0 - 1; }
    int i = 0;
    while (i < n) {
        // a variable starts at i; compare the name
        int j = 0;
        int ok = 1;
        while (j < namelen) {
            if (i + j >= n || _gc_ld8(GC_MAPBUF + i + j) != _gc_ld8(cast<int>(name) + j)) { ok = 0; j = namelen; }
            j = j + 1;
        }
        if (ok == 1 && i + namelen < n && _gc_ld8(GC_MAPBUF + i + namelen) == 61) {
            int v = 0;
            int p = i + namelen + 1;
            while (p < n && _gc_ld8(GC_MAPBUF + p) >= 48 && _gc_ld8(GC_MAPBUF + p) <= 57) {
                v = v * 10 + _gc_ld8(GC_MAPBUF + p) - 48;
                p = p + 1;
            }
            return v;
        }
        while (i < n && _gc_ld8(GC_MAPBUF + i) != 0) { i = i + 1; }
        i = i + 1;
    }
    return 0 - 1;
}

void _gc_init() {
    if (GC_STATE != 0) { return; }
    GC_STATE = 2;
    int reserve = 68719476736;           // 64 GiB of address space
    int base = 0 - 1;
    while (reserve >= 1073741824) {
        base = _gc_map(reserve);
        if (base > 0 && base < 140737488355328) { break; }
        base = 0 - 1;
        reserve = reserve / 4;
    }
    if (base < 0) { return; }
    int pages = reserve / 4096;
    int pt = _gc_map(pages * 8);
    int meta_bytes = reserve / 65536 * GC_META_SIZE + 4096;
    int meta = _gc_map(meta_bytes);
    int fl = _gc_map(4096);
    int runs = _gc_map(GC_MAX_RUNS * 16);
    int ms = _gc_map(1048576);
    int mapbuf = _gc_map(GC_MAPBUF_BYTES);
    int regs = _gc_map(4096);
    int own = _gc_map(4096);
    if (pt < 0 || meta < 0 || fl < 0 || runs < 0 || ms < 0 || mapbuf < 0 || regs < 0 || own < 0) { return; }
    GC_BASE = base; GC_LIMIT = base + reserve; GC_TOP = base;
    GC_PT = pt; GC_PT_BYTES = pages * 8;
    GC_META_BASE = meta; GC_META_BYTES = meta_bytes; GC_META_CUR = meta;
    GC_FL = fl; GC_RUNS = runs; GC_NRUNS = 0;
    GC_MS = ms; GC_MS_CAP = 65536; GC_MS_N = 0;
    GC_MAPBUF = mapbuf; GC_REGS = regs; GC_OWN = own;
    GC_STATE = 1;
    int stress = _gc_env_int(cast<usize>("HYLIAN_GC_STRESS"), 16);
    if (stress > 0) { GC_THRESH = stress; GC_MIN_THRESH = stress; }
    if (_gc_env_int(cast<usize>("HYLIAN_GC_POISON"), 16) > 0) { GC_POISON = 1; }
}

// ---- pages ------------------------------------------------------------------

// n zeroed pages, or 0 when the region is full
int _gc_pages(int n) {
    int i = 0;
    while (i < GC_NRUNS) {
        int ra = _gc_ld(GC_RUNS + i * 16);
        int rn = _gc_ld(GC_RUNS + i * 16 + 8);
        if (rn >= n) {
            if (rn == n) {
                int j = i;
                while (j + 1 < GC_NRUNS) {
                    _gc_st(GC_RUNS + j * 16, _gc_ld(GC_RUNS + (j + 1) * 16));
                    _gc_st(GC_RUNS + j * 16 + 8, _gc_ld(GC_RUNS + (j + 1) * 16 + 8));
                    j = j + 1;
                }
                GC_NRUNS = GC_NRUNS - 1;
            } else {
                _gc_st(GC_RUNS + i * 16, ra + n * 4096);
                _gc_st(GC_RUNS + i * 16 + 8, rn - n);
            }
            return ra;
        }
        i = i + 1;
    }
    if (GC_TOP + n * 4096 > GC_LIMIT) { return 0; }
    int a = GC_TOP;
    GC_TOP = GC_TOP + n * 4096;
    return a;
}

// give n pages back (they read as zero again) and remember the run
void _gc_release(int addr, int n) {
    syscall(28, addr, n * 4096, 4);       // madvise(MADV_DONTNEED)
    int pg = (addr - GC_BASE) / 4096;
    int i = 0;
    while (i < n) { _gc_st(GC_PT + (pg + i) * 8, 0); i = i + 1; }
    if (GC_NRUNS < GC_MAX_RUNS) {
        _gc_st(GC_RUNS + GC_NRUNS * 16, addr);
        _gc_st(GC_RUNS + GC_NRUNS * 16 + 8, n);
        GC_NRUNS = GC_NRUNS + 1;
    }
}

// rebuild the sorted, coalesced list of free runs from the page table
void _gc_rebuild_runs() {
    GC_NRUNS = 0;
    int npg = (GC_TOP - GC_BASE) / 4096;
    int pg = 0;
    while (pg < npg) {
        if (_gc_ld(GC_PT + pg * 8) == 0) {
            int start = pg;
            while (pg < npg && _gc_ld(GC_PT + pg * 8) == 0) { pg = pg + 1; }
            if (pg == npg) {
                GC_TOP = GC_BASE + start * 4096;      // the free tail goes back to the bump pointer
            } else {
                if (GC_NRUNS < GC_MAX_RUNS) {
                    _gc_st(GC_RUNS + GC_NRUNS * 16, GC_BASE + start * 4096);
                    _gc_st(GC_RUNS + GC_NRUNS * 16 + 8, pg - start);
                    GC_NRUNS = GC_NRUNS + 1;
                }
            }
        } else {
            pg = pg + 1;
        }
    }
}

// ---- small-object spans -----------------------------------------------------

int _gc_meta_new() {
    int m = GC_META_FREE;
    if (m != 0) {
        GC_META_FREE = _gc_ld(m);
        int i = 0;
        while (i < GC_META_SIZE) { _gc_st(m + i, 0); i = i + 8; }
        return m;
    }
    if (GC_META_CUR + GC_META_SIZE > GC_META_BASE + GC_META_BYTES) { return 0; }
    m = GC_META_CUR;
    GC_META_CUR = GC_META_CUR + GC_META_SIZE;
    return m;
}

// carve a fresh span for a class and put all its objects on the free list; 0 on failure
int _gc_new_span(int cls, int noscan) {
    int a = _gc_pages(16);
    if (a == 0) { return 0; }
    int meta = _gc_meta_new();
    if (meta == 0) { return 0; }
    int size = _gc_csize(cls);
    int nobj = 65536 / size;
    _gc_st(meta, size); _gc_st(meta + 8, nobj); _gc_st(meta + 16, noscan); _gc_st(meta + 24, cls); _gc_st(meta + 40, a);
    int pg = (a - GC_BASE) / 4096;
    _gc_st(GC_PT + pg * 8, 4 + meta * 256);
    int i = 1;
    while (i < 16) { _gc_st(GC_PT + (pg + i) * 8, 1 + pg * 256); i = i + 1; }
    int fl = GC_FL + (cls * 2 + noscan) * 8;
    int idx = nobj - 1;
    while (idx >= 0) {
        int o = a + idx * size;
        _gc_st(o, _gc_ld(fl));
        _gc_st(fl, o);
        idx = idx - 1;
    }
    return 1;
}

// freed blocks read back as a non-canonical address, so a stale pointer faults instead of working by luck
void _gc_poison(int o, int size) {
    int i = 0;
    while (i < size) { _gc_st(o + i, 6510615555426900570); i = i + 8; }
}

// ---- allocation -------------------------------------------------------------

void _gc_oom() {
    syscall(1, 2, cast<int>(cast<usize>("panic: out of memory\n")), 21);
    syscall(231, 1);
}

usize gc_alloc(int size, int noscan) {
    if (GC_STATE == 0) { _gc_init(); }
    if (size <= 0) { size = 1; }
    size = size + 1;    // a pointer one past the end of the data (end-of-range loops) still lies inside the block
    if (GC_STATE != 1) {
        // no reserved region: plain mapping, never collected
        return cast<usize>(syscall(9, 0, size, 3, 34, -1, 0));
    }
    GC_ALLOCD = GC_ALLOCD + size;
    if (GC_ALLOCD > GC_THRESH && GC_BUSY == 0) { _gc_collect(); }
    if (size <= 2048) {
        int cls = _gc_cls(size);
        int fl = GC_FL + (cls * 2 + noscan) * 8;
        int o = _gc_ld(fl);
        if (o == 0) {
            if (_gc_new_span(cls, noscan) == 0) {
                _gc_collect();
                if (_gc_ld(fl) == 0 && _gc_new_span(cls, noscan) == 0) { _gc_oom(); }
            }
            o = _gc_ld(fl);
        }
        _gc_st(fl, _gc_ld(o));
        int sz = _gc_csize(cls);
        int i = 0;
        while (i < sz) { _gc_st(o + i, 0); i = i + 8; }
        return cast<usize>(o);
    }
    int n = (size + 4095) / 4096;
    int a = _gc_pages(n);
    if (a == 0) {
        _gc_collect();
        a = _gc_pages(n);
        if (a == 0) { _gc_oom(); }
    }
    int pg = (a - GC_BASE) / 4096;
    _gc_st(GC_PT + pg * 8, 2 + n * 256 + noscan * 16);
    int i = 1;
    while (i < n) { _gc_st(GC_PT + (pg + i) * 8, 3 + pg * 256); i = i + 1; }
    return cast<usize>(a);
}

// explicit free (what hylian_array_free ends in); anything that is not a block start is ignored
void gc_free(usize up) {
    int p = cast<int>(up);
    if (GC_STATE != 1 || p < GC_BASE || p >= GC_TOP) { return; }
    int pg = (p - GC_BASE) / 4096;
    int e = _gc_ld(GC_PT + pg * 8);
    int k = e & 7;
    int meta = 0;
    if (k == 4) { meta = e / 256; }
    if (k == 1) { meta = _gc_ld(GC_PT + (e / 256) * 8) / 256; }
    if (meta != 0) {
        int size = _gc_ld(meta);
        int off = p - _gc_ld(meta + 40);
        if (off % size != 0 || off / size >= _gc_ld(meta + 8)) { return; }
        int fl = GC_FL + (_gc_ld(meta + 24) * 2 + _gc_ld(meta + 16)) * 8;
        if (GC_POISON != 0) { _gc_poison(p, size); }
        _gc_st(p, _gc_ld(fl));
        _gc_st(fl, p);
        return;
    }
    if (k == 2 && (e & 8) == 0) {
        if (p != GC_BASE + pg * 4096) { return; }
        _gc_release(p, (e / 256) & 4294967295);
    }
}

// ---- marking ----------------------------------------------------------------

void _gc_push(int addr, int len) {
    if (GC_MS_N == GC_MS_CAP) {
        int ncap = GC_MS_CAP * 2;
        int nms = _gc_map(ncap * 16);
        if (nms < 0) { return; }
        int i = 0;
        while (i < GC_MS_N * 2) { _gc_st(nms + i * 8, _gc_ld(GC_MS + i * 8)); i = i + 1; }
        syscall(11, GC_MS, GC_MS_CAP * 16, 0);
        GC_MS = nms; GC_MS_CAP = ncap;
    }
    _gc_st(GC_MS + GC_MS_N * 16, addr);
    _gc_st(GC_MS + GC_MS_N * 16 + 8, len);
    GC_MS_N = GC_MS_N + 1;
}

// w is a word that might be a pointer into the heap: mark the block it points into
void _gc_mark(int w) {
    int pg = (w - GC_BASE) / 4096;
    int e = _gc_ld(GC_PT + pg * 8);
    int k = e & 7;
    if (k == 0) { return; }
    int meta = 0;
    if (k == 4) { meta = e / 256; }
    if (k == 1) { meta = _gc_ld(GC_PT + (e / 256) * 8) / 256; }
    if (meta != 0) {
        int size = _gc_ld(meta);
        int base = _gc_ld(meta + 40);
        int idx = (w - base) / size;
        if (idx >= _gc_ld(meta + 8)) { return; }
        int word = meta + 64 + (idx / 64) * 8;
        int bit = 1 << (idx % 64);
        if ((_gc_ld(word) & bit) == 0) { return; }          // a free object
        int mword = word + 512;
        int mv = _gc_ld(mword);
        if ((mv & bit) != 0) { return; }
        _gc_st(mword, mv | bit);
        if (_gc_ld(meta + 16) == 0) { _gc_push(base + idx * size, size); }
        return;
    }
    int sp = pg;
    if (k == 3) { sp = e / 256; e = _gc_ld(GC_PT + sp * 8); }
    if ((e & 7) != 2) { return; }
    if ((e & 8) != 0) { return; }
    _gc_st(GC_PT + sp * 8, e | 8);
    if ((e & 16) == 0) { _gc_push(GC_BASE + sp * 4096, ((e / 256) & 4294967295) * 4096); }
}

void _gc_scan(int lo, int hi) {
    lo = (lo + 7) / 8 * 8;
    while (lo + 8 <= hi) {
        int w = _gc_ld(lo);
        if (w >= GC_BASE && w < GC_TOP) { _gc_mark(w); }
        lo = lo + 8;
    }
}

void _gc_drain() {
    while (GC_MS_N > 0) {
        GC_MS_N = GC_MS_N - 1;
        int a = _gc_ld(GC_MS + GC_MS_N * 16);
        int n = _gc_ld(GC_MS + GC_MS_N * 16 + 8);
        _gc_scan(a, a + n);
    }
}

// scan [lo, hi) as roots, skipping this collector's own ranges
void _gc_scan_roots(int lo, int hi) {
    while (lo < hi) {
        int best = 0 - 1;
        int best_start = hi;
        int i = 0;
        while (i < 7) {
            int rs = _gc_ld(GC_OWN + i * 16);
            int re = _gc_ld(GC_OWN + i * 16 + 8);
            if (re > lo && rs < hi) {
                int st = rs;
                if (st < lo) { st = lo; }
                if (st < best_start) { best_start = st; best = i; }
            }
            i = i + 1;
        }
        if (best < 0) {
            _gc_scan(lo, hi);
            _gc_drain();
            return;
        }
        if (best_start > lo) { _gc_scan(lo, best_start); _gc_drain(); }
        lo = _gc_ld(GC_OWN + best * 16 + 8);
    }
}

// ---- collection ---------------------------------------------------------------

// alloc bitmaps from the free lists, mark bits cleared
void _gc_prepare() {
    int npg = (GC_TOP - GC_BASE) / 4096;
    int pg = 0;
    while (pg < npg) {
        int e = _gc_ld(GC_PT + pg * 8);
        int k = e & 7;
        if (k == 4) {
            int meta = e / 256;
            int nobj = _gc_ld(meta + 8);
            int words = (nobj + 63) / 64;
            int w = 0;
            while (w < words) {
                int full = 0 - 1;
                if (w == words - 1 && nobj % 64 != 0) { full = (1 << (nobj % 64)) - 1; }
                _gc_st(meta + 64 + w * 8, full);
                _gc_st(meta + 576 + w * 8, 0);
                w = w + 1;
            }
            pg = pg + 16;
        } else {
            if (k == 2) {
                _gc_st(GC_PT + pg * 8, e - (e & 8));
                pg = pg + ((e / 256) & 4294967295);
            } else {
                pg = pg + 1;
            }
        }
    }
    int l = 0;
    while (l < 48) {
        int o = _gc_ld(GC_FL + l * 8);
        while (o != 0) {
            int opg = (o - GC_BASE) / 4096;
            int oe = _gc_ld(GC_PT + opg * 8);
            int ometa = 0;
            if ((oe & 7) == 4) { ometa = oe / 256; }
            if ((oe & 7) == 1) { ometa = _gc_ld(GC_PT + (oe / 256) * 8) / 256; }
            if (ometa != 0) {
                int idx = (o - _gc_ld(ometa + 40)) / _gc_ld(ometa);
                int wd = ometa + 64 + (idx / 64) * 8;
                _gc_st(wd, _gc_ld(wd) & ((1 << (idx % 64)) ^ (0 - 1)));
            }
            o = _gc_ld(o);
        }
        l = l + 1;
    }
}

// parse one hex number at p, stopping at the first non-hex byte; returns the value, sets GC_REGS[8]
int _gc_hex(int p) {
    int v = 0;
    int c = _gc_ld8(p);
    while ((c >= 48 && c <= 57) || (c >= 97 && c <= 102)) {
        int d = c - 48;
        if (c >= 97) { d = c - 87; }
        v = v * 16 + d;
        p = p + 1;
        c = _gc_ld8(p);
    }
    _gc_st(GC_REGS + 64, p);
    return v;
}

// read /proc/self/maps into GC_MAPBUF; the byte count, or -1 when unreadable or truncated
int _gc_read_maps() {
    int fd = syscall(2, cast<int>(cast<usize>("/proc/self/maps")), 0);
    if (fd < 0) { return 0 - 1; }
    int total = 0;
    while (true) {
        int n = syscall(0, fd, GC_MAPBUF + total, GC_MAPBUF_BYTES - total - 1);
        if (n < 0) { syscall(3, fd); return 0 - 1; }
        if (n == 0) { break; }
        total = total + n;
        if (total >= GC_MAPBUF_BYTES - 1) { syscall(3, fd); return 0 - 1; }
    }
    syscall(3, fd);
    _gc_st(GC_MAPBUF + total, 0);
    return total;
}

void _gc_mark_roots(int len, int sp) {
    int p = GC_MAPBUF;
    int end = GC_MAPBUF + len;
    while (p < end) {
        int lo = _gc_hex(p);
        p = _gc_ld(GC_REGS + 64) + 1;
        int hi = _gc_hex(p);
        p = _gc_ld(GC_REGS + 64) + 1;
        int r = _gc_ld8(p);
        int w = _gc_ld8(p + 1);
        int pr = _gc_ld8(p + 3);
        if (r == 114 && w == 119 && pr == 112) {
            if (sp >= lo && sp < hi) { _gc_scan_roots(sp, hi); } else { _gc_scan_roots(lo, hi); }
        }
        while (p < end && _gc_ld8(p) != 10) { p = p + 1; }
        p = p + 1;
    }
}

void _gc_sweep() {
    int l = 0;
    while (l < 48) { _gc_st(GC_FL + l * 8, 0); l = l + 1; }
    int live = 0;
    int npg = (GC_TOP - GC_BASE) / 4096;
    int pg = 0;
    while (pg < npg) {
        int e = _gc_ld(GC_PT + pg * 8);
        int k = e & 7;
        if (k == 4) {
            int meta = e / 256;
            int nobj = _gc_ld(meta + 8);
            int size = _gc_ld(meta);
            int base = _gc_ld(meta + 40);
            int words = (nobj + 63) / 64;
            int nlive = 0;
            int w = 0;
            while (w < words) {
                int lv = _gc_ld(meta + 64 + w * 8) & _gc_ld(meta + 576 + w * 8);
                while (lv != 0) { lv = lv & (lv - 1); nlive = nlive + 1; }
                w = w + 1;
            }
            if (nlive == 0) {
                _gc_st(meta, GC_META_FREE);
                GC_META_FREE = meta;
                _gc_release(base, 16);
            } else {
                int fl = GC_FL + (_gc_ld(meta + 24) * 2 + _gc_ld(meta + 16)) * 8;
                int idx = nobj - 1;
                while (idx >= 0) {
                    int wd = (idx / 64) * 8;
                    int bit = 1 << (idx % 64);
                    if ((_gc_ld(meta + 64 + wd) & _gc_ld(meta + 576 + wd) & bit) == 0) {
                        int o = base + idx * size;
                        if (GC_POISON != 0 && (_gc_ld(meta + 64 + wd) & bit) != 0) { _gc_poison(o, size); }
                        _gc_st(o, _gc_ld(fl));
                        _gc_st(fl, o);
                    }
                    idx = idx - 1;
                }
                live = live + nlive * size;
            }
            pg = pg + 16;
        } else {
            if (k == 2) {
                int n = (e / 256) & 4294967295;
                if ((e & 8) == 0) { _gc_release(GC_BASE + pg * 4096, n); } else { live = live + n * 4096; }
                pg = pg + n;
            } else {
                pg = pg + 1;
            }
        }
    }
    _gc_rebuild_runs();
    GC_LIVE = live;
    GC_THRESH = live;
    if (GC_THRESH < GC_MIN_THRESH) { GC_THRESH = GC_MIN_THRESH; }
    GC_ALLOCD = 0;
}

void _gc_collect() {
    if (GC_STATE != 1 || GC_BUSY != 0) { return; }
    GC_BUSY = 1;
    int len = _gc_read_maps();
    if (len <= 0) {
        // cannot see the roots: do not collect, and back off
        GC_ALLOCD = 0;
        GC_BUSY = 0;
        return;
    }
    GC_COLLECTIONS = GC_COLLECTIONS + 1;
    _gc_prepare();
    // this collector's own ranges (not roots)
    _gc_st(GC_OWN, GC_BASE);            _gc_st(GC_OWN + 8, GC_LIMIT);
    _gc_st(GC_OWN + 16, GC_PT);         _gc_st(GC_OWN + 24, GC_PT + GC_PT_BYTES);
    _gc_st(GC_OWN + 32, GC_META_BASE);  _gc_st(GC_OWN + 40, GC_META_BASE + GC_META_BYTES);
    _gc_st(GC_OWN + 48, GC_FL);         _gc_st(GC_OWN + 56, GC_FL + 4096);
    _gc_st(GC_OWN + 64, GC_RUNS);       _gc_st(GC_OWN + 72, GC_RUNS + GC_MAX_RUNS * 16);
    _gc_st(GC_OWN + 80, GC_MS);         _gc_st(GC_OWN + 88, GC_MS + GC_MS_CAP * 16);
    _gc_st(GC_OWN + 96, GC_MAPBUF);     _gc_st(GC_OWN + 104, GC_MAPBUF + GC_MAPBUF_BYTES);
    _gc_spill(GC_REGS);
    _gc_scan(GC_REGS, GC_REGS + 48);
    _gc_drain();
    _gc_mark_roots(len, _gc_sp());
    _gc_sweep();
    GC_BUSY = 0;
}
