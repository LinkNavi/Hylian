include { std.io, }
array<int> make(int n) { array<int> a = []; for (int i = 0; i < n; i++) { a.push(i + 1); } return a; }
int sum(array<int> a) { int s = 0; for (int i = 0; i < a.len; i++) { s += a[i]; } return s; }
fn() -> int total_of(array<int> a) {
    return fn() -> int { return sum(a); };
}
int use_closure() {
    array<int> a = make(10);
    fn() -> int f = fn() -> int { return sum(a) + a.len; };
    return f() + f();
}
Error? main() {
    array<int> keep = make(5);
    fn() -> int g = total_of(keep);
    array<int> noise = make(40);
    println(g() + noise.len);
    println(use_closure());
    return nil;
}
