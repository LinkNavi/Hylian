include { io, }
struct P { uint8 tag; float x; int32 n; }
struct V3 { float32 x; float32 y; float32 z; }
struct Cam { V3 pos; V3 target; V3 up; float32 fovy; int32 proj; }
struct Mix { uint8 a; V3 v; uint16 b; int c; uint8 d; }
extern void fill(*P p);
extern float byval(P p);
extern P make(int32 n);
extern void cam(*Cam c);
extern float32 camsum(Cam c);
extern void mix(*Mix m);
extern int32 mixsum(Mix m);
int main() {
    P p; fill(&p); println("{{p.tag}} {{p.x}} {{p.n}}"); println("{{byval(p)}}");
    P q = make(9); println("{{q.tag}} {{q.x}} {{q.n}}");
    Cam c; cam(&c); println("{{c.pos.x}} {{c.target.y}} {{c.up.z}} {{c.fovy}} {{c.proj}}"); println("{{camsum(c)}}");
    V3 v = c.up; c.pos = v; println("{{c.pos.z}} {{c.target.x}}");
    Mix m; mix(&m); println("{{m.a}} {{m.v.z}} {{m.b}} {{m.c}} {{m.d}} {{mixsum(m)}}");
    return 0;
}
