include { std.io, std.string, }
// Errors, multi values and a heap string kept in a global across many collections
static str g_msg = "start";
Error? check(int i) {
    if (i % 3 == 0) { return Err("bad value {{i}}"); }
    return nil;
}
(int, Error?) pair(int i) {
    if (i % 5 == 0) { return (0, Err("five {{i}}")); }
    return (i, nil);
}
Error? main() {
    int bad = 0;
    int sum = 0;
    for (int i = 0; i < 1500000; i++) {
        Error? e = check(i);
        if (e != nil) { bad += 1; }
        v, e2 := pair(i);
        sum += v % 11;
        if (i == 700000) { g_msg = "kept {{i}}"; }
    }
    println(bad);
    println(sum);
    println(g_msg);
    return nil;
}
