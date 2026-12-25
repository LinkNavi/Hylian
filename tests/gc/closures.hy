include { std.io, }
fn(int) -> int make_adder(int n) { return fn(int x) -> int { return x + n; }; }
int apply(fn(int) -> int f, int v) { return f(v); }
Error? main() {
    int sum = 0;
    for (int i = 0; i < 3000000; i++) {
        fn(int) -> int f = make_adder(i);
        sum += apply(f, 1) % 7;
    }
    println(sum);
    return nil;
}
