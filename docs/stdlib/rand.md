# std.rand

Random numbers, after Go's `math/rand`. It seeds itself; call `rand_seed` only when you want
the same sequence every run. Not for passwords or keys.

```hylian
include { std.rand, }

int die = rand_range(1, 6);      // both ends included
int i = rand_int(names.len);     // 0 .. n-1
float f = rand_float();          // 0.0 up to, not including, 1.0
shuffle(deck);
rand_seed(42);
```
