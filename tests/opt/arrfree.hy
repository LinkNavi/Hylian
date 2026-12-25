include { std.io, }
// Arrays the compiler may free (they never escape) next to ones it must not.
class Holder { array<int> items; }
static array<int> g_keep = [];

int sum(array<int> a) { int s = 0; for (int i = 0; i < a.len; i++) { s += a[i]; } return s; }

// fresh array returned: the caller owns it and may free it after its last use
array<int> make(int n) {
    array<int> a = [];
    for (int i = 0; i < n; i++) { a.push(i * i); }
    return a;
}
// returns its argument: NOT fresh
array<int> same(array<int> a) { return a; }
// stores its argument somewhere: the parameter is retained
void stash(array<int> a) { g_keep = a; }
// returns an array it did not allocate (a global)
array<int> kept() { return g_keep; }

void fill(Holder h, int n) { array<int> a = make(n); h.items = a; }
// too big to inline, hands its argument back: callers keep ownership of the array
array<int> pad_to(array<int> a, int n) {
    int i = a.len;
    while (i < n) { a.push(i * 3 + 1); i += 1; }
    int s = 0;
    for (int k = 0; k < a.len; k++) { s += a[k] * (k + 1) - (s % 7); }
    if (s % 2 == 0) { a.push(s % 11); } else { a.push(s % 13); }
    if (a.len > 100) { a.pop(); a.pop(); }
    for (int k = 0; k < 3; k++) { a.push(k * s % 5); }
    while (a.len > 60) { a.pop(); }
    return a;
}
int handed_back(int n) {
    array<int> a = make(n);
    array<int> b = pad_to(a, n + 4);   // b is another name for a
    array<int> c = make(5);            // allocated while b is still in use
    return sum(b) + c.len + a.len;
}
int temp_in_loop(int rounds) {
    int t = 0;
    for (int r = 0; r < rounds; r++) {
        array<int> a = [];
        for (int i = 0; i < 10; i++) { a.push(i + r); }
        t += sum(a);
    }
    return t;
}
int early_exit(int n) {
    array<int> a = make(n);
    if (n > 5) { return sum(a); }
    array<int> b = make(n + 1);
    return sum(a) * 100 + sum(b);
}
int conditional(int c) {
    array<int> a = [];
    if (c > 0) { a.push(c); a.push(c * 2); }
    int s = 0;
    if (c > 1) { s = sum(a) + 1000; } else { s = a.len; }
    return s;
}
int via_copy(int n) {
    array<int> a = make(n);
    array<int> b = a;
    b.push(7);
    return sum(a) + b.len;
}
int owner_chain(int n) {
    array<int> a = make(n);
    array<int> b = same(a);         // alias of a: a must stay alive while b is used
    return sum(b) + a.len;
}
int stored(int n) {
    array<int> a = make(n);
    stash(a);                        // retained by a global: never freed
    array<int> junk = make(3);
    return sum(junk);
}
int holder_field(int n) {
    Holder h = new Holder();
    h.items = make(n);
    return sum(h.items);
}
int nested(int n) {
    array<array<int>> rows = [];
    for (int i = 0; i < n; i++) { rows.push(make(i + 1)); }
    int s = 0;
    for (int i = 0; i < rows.len; i++) { s += sum(rows[i]); }
    return s;
}
int recursive(int d) {
    array<int> a = make(d);
    if (d == 0) { return 0; }
    return sum(a) + recursive(d - 1);
}
int with_break(int n) {
    int s = 0;
    for (int i = 0; i < n; i++) {
        array<int> a = make(i);
        if (i == 4) { break; }
        if (i % 2 == 0) { continue; }
        s += sum(a);
    }
    return s;
}
int zeros_reuse() {
    int s = 0;
    for (int r = 0; r < 50; r++) {
        int z[16];                   // must read as zero even when recycled from a freed block
        for (int i = 0; i < 16; i++) { s += z[i]; z[i] = r + i; }
    }
    return s;
}
Error? main() {
    println(temp_in_loop(50));
    println(handed_back(9)); println(handed_back(70));
    println(early_exit(3)); println(early_exit(9));
    println(conditional(0)); println(conditional(1)); println(conditional(5));
    println(via_copy(6));
    println(owner_chain(5));
    println(stored(4)); println(kept().len); println(sum(kept()));
    println(holder_field(7));
    Holder hh = new Holder();
    fill(hh, 6);
    array<int> noise = make(50);
    println(sum(hh.items) + noise.len);
    println(nested(6));
    println(recursive(8));
    println(with_break(10));
    println(zeros_reuse());
    int big = 0;
    for (int k = 0; k < 2000; k++) { array<int> t = make(100); big += t[99]; }
    println(big);
    return nil;
}
