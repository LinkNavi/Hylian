include { std.io, }
int pick(array<int> a, int i) { return a[i]; }
void put(array<int> a, int i, int v) { a[i] = v; }
Error? main() {
    int a[4];
    put(a, 3, 9);
    println(pick(a, 3));
    if (pick(a, 0) == 0) { put(a, 4, 1); }
    println("not reached");
    return nil;
}
