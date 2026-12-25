include { io, }

struct Color { uint8 r; uint8 g; uint8 b; uint8 a; }
struct Blob { int32 v[4]; uint8 name[16]; }
struct Handle {}
extern int32 sum_color(Color c);
extern int32 sum_blob(*Blob b);
extern *Handle hopen(int32 n);
extern int32 hget(*Handle h);
extern int32 apply(fn(int32, int32) -> int32 f, int32 a);
extern int32 snprintf(str buf, usize n, str fmt, ...);
extern uint64 strlen(str s);

const str GREETING = "hello";
static uint8 buf[64];
int32 add(int32 a, int32 b) { return a + b; }

int main() {
    Blob b;
    b.v = [5, 0, 0, 6];
    b.name[1] = 7;
    b.v[0] += 1;
    *Handle h = hopen(42);
    float32 f = 2.5;
    snprintf(cast<str>(&buf), 64, "%.1f %d", f, b.v.len);
    println(cast<str>(&buf));
    println("{{sum_color(Color { r: 1, g: 2, b: 3, a: 4 })}} {{sum_blob(&b)}} {{hget(h)}} {{apply(addrof_fn(add), 5)}} {{strlen(GREETING)}}");
    return 0;
}
