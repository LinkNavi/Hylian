include {
    std.math,
    vec,
}

struct Ray      { V3 origin; V3 dir; }
struct Material { V3 color; float reflect; float shine; }
struct Sphere   { V3 center; float radius; Material mat; }
struct Hit      { float t; V3 point; V3 normal; Material mat; }

V3 at(Ray r, float t) { return r.origin + r.dir * t; }

Hit miss() {
    V3 zero = v3(0.0, 0.0, 0.0);
    return Hit { t: -1.0, point: zero, normal: zero, mat: Material { color: zero, reflect: 0.0, shine: 0.0 } };
}

Hit hit_sphere(Sphere s, Ray r) {
    V3 oc = r.origin - s.center;
    float b = dot(oc, r.dir);
    float disc = b * b - (dot(oc, oc) - s.radius * s.radius);
    if (disc < 0.0) { return miss(); }
    float t = -b - sqrt(disc);
    if (t < 0.001) { return miss(); }
    V3 p = at(r, t);
    return Hit { t: t, point: p, normal: (p - s.center) / s.radius, mat: s.mat };
}

// The ground is the plane y = 0, painted as a checkerboard.
Hit hit_floor(Ray r) {
    if (r.dir.y > -0.0001) { return miss(); }
    float t = -r.origin.y / r.dir.y;
    if (t < 0.001) { return miss(); }
    V3 p = at(r, t);
    int tile = cast<int>(floor(p.x)) + cast<int>(floor(p.z));
    V3 color = (tile % 2 == 0) ? v3(0.9, 0.9, 0.9) : v3(0.15, 0.15, 0.2);
    return Hit { t: t, point: p, normal: v3(0.0, 1.0, 0.0), mat: Material { color: color, reflect: 0.25, shine: 20.0 } };
}

Hit closest_hit(array<Sphere> spheres, Ray r) {
    Hit best = hit_floor(r);
    for (i in 0..spheres.len) {
        Sphere s = spheres[i];
        Hit h = hit_sphere(s, r);
        if (h.t > 0.0 && (best.t < 0.0 || h.t < best.t)) { best = h; }
    }
    return best;
}
