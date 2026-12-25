include { io, slices, rand, os.env, os.fs, }

struct P { str name; int age; }

int main() {
    array<int> n = [5, 2, 9, 1, 5, 6];
    sort(n);
    for (x in n) { print("{{x}} "); }
    reverse(n);
    println("| {{n[0]}} {{has(n, 9)}} {{has(n, 3)}} {{find(n, 1)}}");

    array<str> s = ["pear", "apple", "fig", "Apple"];
    sort(s);
    for (x in s) { print("{{x}} "); }
    str fig = "f" + "ig";
    println("| {{find(s, fig)}}");

    array<float> f = [2.5, -1.0, 2.0];
    sort(f);
    println("{{f[0]}} {{f[1]}} {{f[2]}}");

    // stable: equal ages keep their order
    array<P> p = [P{name: "a", age: 30}, P{name: "b", age: 20}, P{name: "c", age: 30}, P{name: "d", age: 20}];
    sort_by(p, fn(P x, P y) -> bool { return x.age < y.age; });
    for (q in p) { print("{{q.name}}{{q.age}} "); }
    println("");

    array<int> empty = [];
    sort(empty);
    reverse(empty);

    rand_seed(1);
    bool in_range = true;
    array<int> deck = [];
    int i = 0;
    while (i < 1000) {
        int d = rand_range(1, 6);
        float g = rand_float();
        if (d < 1 || d > 6 || g < 0.0 || g >= 1.0) { in_range = false; }
        if (i < 20) { deck.push(i); }
        i += 1;
    }
    shuffle(deck);
    sort(deck);
    println("{{in_range}} {{deck.len}} {{deck[0]}} {{deck[19]}}");

    println(getenv("HYLIAN_TEST_VAR"));
    str? missing = lookup_env("HYLIAN_NOT_SET");
    if (!missing) { println("unset [{{getenv(fig)}}]"); }

    str path = "everyday.tmp";
    remove(path);
    Error? e = append_file(path, "one ");
    e = append_file(path, "two");
    println(read_all(path));
    remove(path);
    Error? bad = append_file("/no/such/dir/x", "y");
    if (bad) { println("{{bad.message()}}"); }
    return 0;
}
