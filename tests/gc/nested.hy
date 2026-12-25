include { std.io, }
// arrays of arrays that escape into an object field (so the compiler cannot free them) and are
// then replaced: only the collector can reclaim the old rows and their elements
class Table { array<array<int>> rows; array<str> names; }
array<array<int>> build(int n) {
    array<array<int>> rows = [];
    for (int r = 0; r < n; r++) {
        array<int> row = [];
        for (int c = 0; c < 30; c++) { row.push(r * c); }
        rows.push(row);
    }
    return rows;
}
Error? main() {
    Table t = new Table();
    int sum = 0;
    for (int round = 0; round < 20000; round++) {
        t.rows = build(50);
        t.names = [];
        for (int i = 0; i < 5; i++) { t.names.push("n{{round}}-{{i}}"); }
        sum += t.rows[49][29] + t.names.len;
    }
    println(sum);
    println(t.names[4]);
    return nil;
}
