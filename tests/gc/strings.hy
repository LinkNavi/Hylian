include { std.io, std.string, }
// ~700 MB of short-lived strings; the collector must keep the process small
str label(int i) { return "row-{{i}}-" + "x" + "{{i * 7}}"; }
Error? main() {
    int sum = 0;
    for (int i = 0; i < 4000000; i++) {
        str s = label(i);
        str t = concat(s, "-tail");
        sum += length(t);
    }
    println(sum);
    return nil;
}
