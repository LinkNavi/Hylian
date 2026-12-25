include { io, string, }

struct P { int x; }
enum E { A, B }

class Secret {
    private int x;
    Secret() { x = 4; }
    int get() { f := fn() -> int { return self.x; }; return f(); }
}

static array<int> g = [1, 2];

int pick(E e) { switch (e) { case E.A: { return 1; } case E.B: { return 2; } } }

int? maybe(int v) { if (v > 0) { return v; } return nil; }

int narrowed(int v) {
    int? a = maybe(v);
    int? b = maybe(v);
    if (a == nil || b == nil) { return 0; }
    int sum = a + b;
    int? c = maybe(v);
    if (c != nil && c > 0) { sum += c; }
    int? d;
    if (v > 1) { d = 1; } else { d = 2; }
    sum += d;
    return sum + (c != nil ? c : 0);
}

int main() {
    for (c in "ab") { println("{{c}}"); }
    switch ("a" + "") { case "a": { println("matched"); } }
    println("{{g.len + g[1]}}");
    array<P> ps = [P { x: 5 }, P { x: 6 }];
    int sum = 0;
    for (p in ps) { sum += p.x; p.x = 0; }
    println("{{sum}} {{ps[0].x}}");
    Secret s = new Secret();
    println("{{s.get()}} {{pick(E.B)}}");
    int? n = 3;
    if (n == nil) { return 1; }
    int m = n;
    println("{{m}}");
    println("{{narrowed(3)}} {{narrowed(0)}}");
    multi<int | str> u = 42;
    u = "s";
    println("{{u.tag}}");
    u = 7;
    int uv = u.value;
    println("{{u.tag}} {{uv}}");
    return 0;
}
