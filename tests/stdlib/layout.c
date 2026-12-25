typedef struct { unsigned char tag; double x; int n; } P;
typedef struct { float x,y,z; } V3;
typedef struct { V3 pos, target, up; float fovy; int proj; } Cam;
typedef struct { unsigned char a; V3 v; unsigned short b; long c; unsigned char d; } Mix;
void fill(P *p){ p->tag=1; p->x=2.5; p->n=3; }
double byval(P p){ return p.tag + p.x + p.n; }
P make(int n){ P p={4,5.5,n}; return p; }
void cam(Cam *c){ Cam v={{1,2,3},{4,5,6},{7,8,9},45,2}; *c=v; }
float camsum(Cam c){ return c.pos.x+c.target.y+c.up.z+c.fovy+c.proj; }
void mix(Mix *m){ Mix v={1,{2,3,4},5,6,7}; *m=v; }
int mixsum(Mix m){ return m.a+m.v.x+m.v.y+m.v.z+m.b+m.c+m.d; }
