# std.slices

Sorting and searching for arrays, after Go's `slices`.

```hylian
include { std.slices, }

sort(scores);                    // ints, floats and strings, smallest first
sort_by(players, fn(Player a, Player b) -> bool { return a.score > b.score; });
reverse(names);
bool found = has(names, "link");
int i = find(names, "link");     // -1 when it isn't there
```

`sort_by` is stable: elements that compare equal keep their order. `sort` can't order structs;
use `sort_by`.
