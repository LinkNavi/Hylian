# RayTracer

A small ray tracer in Hylian: reflections, hard shadows, Phong highlights, a checkerboard
floor, 2x2 anti-aliasing and gamma correction. It writes a PPM image to stdout.

```sh
zora build
./zora-build/bin/raytracer > out.ppm
```

| File | Role |
|---|---|
| `src/vec.hy` | `V3` and its operators (`+ - * /`, unary `-`) through `V3_op_*` functions |
| `src/scene.hy` | rays, materials, spheres, the floor, `closest_hit` |
| `src/trace.hy` | shading and recursive reflection |
| `src/main.hy` | camera, scene, render loop |

Needs the repo's compiler (operator overloading is newer than an installed `hylian`):
put it first on `PATH` and set `HYLIAN_LIB` to the repo's `stdlib` when running `zora build`.
