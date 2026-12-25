include {
    std.io,
    std.math,
    vec,
    scene,
    trace,
}

const int WIDTH = 960;
const int HEIGHT = 540;
const int SAMPLES = 2;      // SAMPLES x SAMPLES rays per pixel

Material mirror(V3 color, float reflect) { return Material { color: color, reflect: reflect, shine: 80.0 }; }

Ray camera_ray(float u, float v) {
    V3 eye = v3(0.0, 1.8, 1.0);
    V3 dir = unit(v3(u * 1.6, v * 0.9 - 0.25, -1.0));
    return Ray { origin: eye, dir: dir };
}

// Gamma-encode a linear 0..1 channel to a byte.
int to_byte(float c) { return cast<int>(255.0 * sqrt(fclamp(c, 0.0, 1.0))); }

V3 render_pixel(array<Sphere> spheres, int px, int py) {
    V3 sum = v3(0.0, 0.0, 0.0);
    for (int sy = 0; sy < SAMPLES; sy++) {
        for (int sx = 0; sx < SAMPLES; sx++) {
            float u = ((cast<float>(px) + (cast<float>(sx) + 0.5) / SAMPLES) / WIDTH) * 2.0 - 1.0;
            float v = 1.0 - ((cast<float>(py) + (cast<float>(sy) + 0.5) / SAMPLES) / HEIGHT) * 2.0;
            sum += trace(spheres, camera_ray(u, v), MAX_BOUNCES);
        }
    }
    return sum / cast<float>(SAMPLES * SAMPLES);
}

void main() {
    array<Sphere> spheres = [
        Sphere { center: v3( 0.0, 1.0, -5.0), radius: 1.0, mat: mirror(v3(0.9, 0.2, 0.2), 0.3) },
        Sphere { center: v3(-2.4, 1.0, -6.0), radius: 1.0, mat: mirror(v3(0.95, 0.95, 0.95), 0.85) },
        Sphere { center: v3( 2.4, 1.0, -6.0), radius: 1.0, mat: mirror(v3(0.2, 0.7, 0.3), 0.2) },
        Sphere { center: v3( 3.4, 1.0, -6.0), radius: 2.0, mat: mirror(v3(0.2, 0.7, 0.3), 0.2) },
        Sphere { center: v3( 1.1, 0.4, -3.4), radius: 0.4, mat: mirror(v3(0.95, 0.8, 0.2), 0.4) }
    ];
    println("P3");
    println("{{WIDTH}} {{HEIGHT}}");
    println("255");
    for (int py = 0; py < HEIGHT; py++) {
        for (int px = 0; px < WIDTH; px++) {
            V3 c = render_pixel(spheres, px, py);
            println("{{to_byte(c.x)}} {{to_byte(c.y)}} {{to_byte(c.z)}}");
        }
    }
}
