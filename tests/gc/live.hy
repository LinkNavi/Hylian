include { std.io, std.string, }
// what is still referenced must survive every collection: a long list of strings and arrays kept
// alive by an object while a lot of garbage is made around it
class Keep { array<str> names; array<array<int>> data; }
Error? main() {
    Keep k = new Keep();
    k.names = [];
    k.data = [];
    int check = 0;
    for (int i = 0; i < 200000; i++) {
        str s = "keep-{{i}}";
        array<int> a = [];
        a.push(i); a.push(i * 2); a.push(i * 3);
        if (i % 50 == 0) { k.names.push(s); k.data.push(a); }
        str junk = concat(s, concat("-", s));
        check += length(junk) % 3;
    }
    int ok = 0;
    for (int j = 0; j < k.names.len; j++) {
        array<int> a = k.data[j];
        if (a[0] == j * 50 && a[2] == j * 150) { ok += 1; }
        if (k.names[j] == "keep-{{j * 50}}") { ok += 1; }
    }
    println(check);
    println(k.names.len);
    println(ok);
    return nil;
}
