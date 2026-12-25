#include <stdlib.h>
typedef struct { unsigned char r, g, b, a; } Color;
typedef struct { int v[4]; unsigned char name[16]; } Blob;
struct Handle { int n; };
int sum_color(Color c) { return c.r + c.g + c.b + c.a; }
int sum_blob(Blob *b) { return b->v[0] + b->v[3] + b->name[1]; }
struct Handle *hopen(int n) { struct Handle *h = malloc(sizeof *h); h->n = n; return h; }
int hget(struct Handle *h) { return h->n; }
int apply(int (*f)(int, int), int a) { return f(a, 10); }
