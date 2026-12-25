include { io, }

struct P { str name; int age; }

P make(str name, int age) { P p; p.name = name; p.age = age; return p; }
void add(array<P> a, int n) { P p; p.name = "added"; p.age = n; a.push(p); }
array<P> pair() { return [P{name: "a", age: 1}, P{name: "b", age: 2}]; }
void noise() { int x = 111; int y = 222; int z = x + y; println("{{z}}"); }
void show(array<P> a) { for (p in a) { println("{{p.name}} {{p.age}}"); } }

int main() {
    array<P> a = pair();
    add(a, 7);
    a.push(make("made", 4));
    noise();
    show(a);

    P t = a[0];          // a copy
    a[0] = a[1];
    a[1] = t;
    t.age = 99;          // must not reach into the array
    a[0].age = 20;       // but this changes the element
    show(a);

    P last = a.pop();
    println("{{last.name}} {{a.len}}");
    return 0;
}
