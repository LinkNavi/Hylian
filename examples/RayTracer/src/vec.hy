include {
    std.math,
}

struct V3 { float x; float y; float z; }

V3 v3(float x, float y, float z) { return V3 { x: x, y: y, z: z }; }

V3 V3_op_add(V3 a, V3 b)         { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
V3 V3_op_sub(V3 a, V3 b)         { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
V3 V3_op_mul_V3(V3 a, V3 b)      { return v3(a.x * b.x, a.y * b.y, a.z * b.z); }
V3 V3_op_mul_float(V3 a, float k) { return v3(a.x * k, a.y * k, a.z * k); }
V3 V3_op_div_float(V3 a, float k) { return a * (1.0 / k); }
V3 V3_op_neg(V3 a)               { return v3(0.0 - a.x, 0.0 - a.y, 0.0 - a.z); }

float dot(V3 a, V3 b)  { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 unit(V3 a)          { return a / sqrt(dot(a, a)); }
V3 reflect(V3 d, V3 n) { return d - n * (2.0 * dot(d, n)); }
