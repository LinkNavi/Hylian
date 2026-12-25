include {
    std.io,
}
struct P { int x; int y; }

P P_op_add(P a, P b) { return P { x: a.x + b.x, y: a.y + b.y }; }
P P_op_sub(P a, P b) { return P { x: a.x - b.x, y: a.y - b.y }; }
P P_op_neg(P a) { return P { x: 0 - a.x, y: 0 - a.y }; }
P P_op_mul_P(P a, P b) { return P { x: a.x * b.x, y: a.y * b.y }; }
P P_op_mul(P a, int k) { return P { x: a.x * k, y: a.y * k }; }
bool P_op_eq(P a, P b) { return a.x == b.x && a.y == b.y; }

int main() {
    P a = P { x: 1, y: 2 };
    P b = P { x: 10, y: 20 };
    P e = P { x: 11, y: 22 };
    P c = (a + b) * 2 - a;
    println("{{c.x}} {{c.y}} {{a + b == e}} {{a == b}} {{1 + 2}}");
    P d = -a;
    d += b;
    d *= 2;
    d *= a;
    println("{{d.x}} {{d.y}}");
    return 0;
}
