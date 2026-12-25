// slices: sorting and searching for arrays of any type, after Go's `slices`.
//
//   include { std.slices, }
//
//   sort(scores);                          // ints, floats and strings
//   sort_by(players, fn(Player a, Player b) -> bool { return a.score > b.score; });
//   reverse(names);
//   if (has(names, "link")) { ... }
//   int i = find(names, "link");           // -1 when it isn't there

// sort_by: stable merge sort; `less(a, b)` says whether a belongs before b.
void sort_by<T>(array<T> a, fn(T, T) -> bool less) {
    int n = a.len;
    array<T> tmp = [];
    for (x in a) { tmp.push(x); }

    int width = 1;
    while (width < n) {
        int lo = 0;
        while (lo < n) {
            int mid = lo + width;
            if (mid > n) { mid = n; }
            int hi = mid + width;
            if (hi > n) { hi = n; }
            int i = lo;
            int j = mid;
            int k = lo;
            while (k < hi) {
                bool right = i >= mid;
                if (i < mid && j < hi) { right = less(a[j], a[i]); }
                if (right) { tmp[k] = a[j]; j += 1; }
                else { tmp[k] = a[i]; i += 1; }
                k += 1;
            }
            lo = hi;
        }
        int c = 0;
        while (c < n) { a[c] = tmp[c]; c += 1; }
        width = width * 2;
    }
}

// sort: smallest first.
void sort<T>(array<T> a) {
    fn(T, T) -> bool less = fn(T x, T y) -> bool { return x < y; };
    sort_by(a, less);
}

// reverse: flips the array in place.
void reverse<T>(array<T> a) {
    int i = 0;
    int j = a.len - 1;
    while (i < j) {
        T t = a[i];
        a[i] = a[j];
        a[j] = t;
        i += 1;
        j -= 1;
    }
}

// find: the index of the first element equal to v, or -1.
int find<T>(array<T> a, T v) {
    int i = 0;
    while (i < a.len) {
        if (a[i] == v) { return i; }
        i += 1;
    }
    return -1;
}

bool has<T>(array<T> a, T v) { return find(a, v) >= 0; }
