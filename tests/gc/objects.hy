include { std.io, }
// objects made with `new` outlive their creator (returned, held in a global) and are reclaimed
class Point { public int x; public int y; Point(int a, int b) { x = a; y = b; } int sum() { return x + y; } }
Point make(int a, int b) { Point p = new Point(a, b); return p; }
Point keep = new Point(0, 0);
Error? main() {
    int total = 0;
    for (int i = 0; i < 2000000; i++) {
        Point p = make(i, 1);
        total += p.sum();
        if (i % 1000 == 0) { keep = p; }
    }
    println(total);
    println(keep.x);
    return nil;
}
