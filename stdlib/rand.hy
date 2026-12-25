// rand: random numbers, after Go's math/rand. Seeded from the kernel on first
// use, so there is nothing to set up. Not for passwords or keys.
//
//   include { std.rand, }
//
//   int die = rand_range(1, 6);       // both ends included
//   int i = rand_int(names.len);      // 0 .. n-1
//   float f = rand_float();           // 0.0 up to, not including, 1.0
//   shuffle(deck);
//   rand_seed(42);                    // same sequence every run

include { platform.linux_x86_64, }

static int _rand_state = 0;
static bool _rand_seeded = false;

void rand_seed(int seed) {
    _rand_state = seed;
    _rand_seeded = true;
}

// 31 random bits
static int _rand_next() {
    if (!_rand_seeded) {
        int seed = 0;
        syscall(318, cast<int>(&seed), 8, 0); // getrandom
        rand_seed(seed);
    }
    _rand_state = _rand_state * 6364136223846793005 + 1442695040888963407;
    return (_rand_state >> 33) & 2147483647;
}

// rand_int: 0 up to, not including, n. Returns 0 when n < 1.
int rand_int(int n) {
    if (n < 1) { return 0; }
    return _rand_next() % n;
}

int rand_range(int lo, int hi) { return lo + rand_int(hi - lo + 1); }

float rand_float() {
    float r = cast<float>(_rand_next());
    return r / 2147483648.0;
}

void shuffle<T>(array<T> a) {
    int i = a.len - 1;
    while (i > 0) {
        int j = rand_int(i + 1);
        T t = a[i];
        a[i] = a[j];
        a[j] = t;
        i -= 1;
    }
}
