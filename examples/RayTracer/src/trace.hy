include {
    std.math,
    vec,
    scene,
}

const int MAX_BOUNCES = 4;

V3 light_position() { return v3(-7.0, 6.0, -2.0); }

V3 sky(Ray r) {
    float k = 0.5 * (r.dir.y + 1.0);
    return v3(1.0, 1.0, 1.0) * (1.0 - k) + v3(0.35, 0.6, 1.0) * k;
}

V3 shade(array<Sphere> spheres, Ray r, Hit h, int depth) {
    V3 to_light = light_position() - h.point;
    float dist = sqrt(dot(to_light, to_light));
    V3 l = to_light / dist;

    Hit blocker = closest_hit(spheres, Ray { origin: h.point, dir: l });
    bool lit = blocker.t < 0.0 || blocker.t > dist;

    float diffuse = lit ? fmax(dot(h.normal, l), 0.0) : 0.0;
    float spec = lit ? pow(fmax(dot(reflect(-l, h.normal), -r.dir), 0.0), h.mat.shine) : 0.0;
    V3 local = h.mat.color * (0.15 + 0.85 * diffuse) + v3(1.0, 1.0, 1.0) * (0.5 * spec);

    if (depth == 0 || h.mat.reflect == 0.0) { return local; }
    V3 bounced = trace(spheres, Ray { origin: h.point, dir: reflect(r.dir, h.normal) }, depth - 1);
    return local * (1.0 - h.mat.reflect) + bounced * h.mat.reflect;
}

V3 trace(array<Sphere> spheres, Ray r, int depth) {
    Hit h = closest_hit(spheres, r);
    if (h.t < 0.0) { return sky(r); }
    return shade(spheres, r, h, depth);
}
