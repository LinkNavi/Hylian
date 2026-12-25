// os.env: environment variables, after Go's os package.
//
//   include { std.os.env, }
//
//   str home = getenv("HOME");            // "" when unset
//   str? port = lookup_env("PORT");       // nil when unset
//
// Read from /proc/self/environ: the environment the program started with.
// Linux only.

include {
    platform.linux_x86_64,
    string,
}

str? lookup_env(str name) {
    int fd = syscall(NR_OPEN, cast<int>("/proc/self/environ"), 0, 0);
    if (fd < 0) { return nil; }
    int cap = 131072;
    usize buf = raw_alloc(cap);
    int n = 0;
    while (n < cap - 1) {
        int got = syscall(NR_READ, fd, cast<int>(buf) + n, cap - 1 - n);
        if (got <= 0) { break; }
        n += got;
    }
    syscall(NR_CLOSE, fd, 0, 0);

    // NUL-separated NAME=value entries; fresh memory from raw_alloc ends the last one
    str prefix = name + "=";
    str? found = nil;
    int i = 0;
    while (i < n) {
        str entry = cast<str>(buf + cast<usize>(i));
        if (starts_with(entry, prefix)) {
            found = "" + slice(entry, length(prefix), length(entry));
            break;
        }
        i += length(entry) + 1;
    }
    raw_free(buf, cap);
    return found;
}

str getenv(str name) {
    str? v = lookup_env(name);
    if (v) { return v; }
    return "";
}
