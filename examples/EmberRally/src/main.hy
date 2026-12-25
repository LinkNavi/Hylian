// Ember Rally: two paddles, one spark and a drifting stone.
include { vendors.raylib, }

const int WIDTH = 800;
const int HEIGHT = 480;
const int WIN_SCORE = 7;

// Moves a paddle's top edge while a key is held, keeping it on screen.
float32 steer(float32 y, int32 up, int32 down, float32 dt) {
    float32 speed = 420.0;
    if (IsKeyDown(up)) { y -= speed * dt; }
    if (IsKeyDown(down)) { y += speed * dt; }
    if (y < 0.0) { y = 0.0; }
    if (y > 390.0) { y = 390.0; }
    return y;
}

void main() {
    InitWindow(WIDTH, HEIGHT, "Ember Rally");
    SetTargetFPS(60);

    Color night = Color { r: 18, g: 16, b: 28, a: 255 };
    Color moss = Color { r: 110, g: 200, b: 140, a: 255 };
    Color dusk = Color { r: 150, g: 130, b: 230, a: 255 };
    Color rock = Color { r: 90, g: 86, b: 110, a: 255 };

    Rectangle left = Rectangle { x: 30.0, y: 195.0, width: 14.0, height: 90.0 };
    Rectangle right = Rectangle { x: 756.0, y: 195.0, width: 14.0, height: 90.0 };
    Vector2 spark = Vector2 { x: 400.0, y: 60.0 };
    Vector2 stone = Vector2 { x: 400.0, y: 240.0 };
    float32 stone_speed = 70.0;
    float32 vx = 300.0;
    float32 vy = 150.0;
    float32 wait = 1.0;     // pause before each serve
    int heat = 0;           // paddle hits this rally
    int left_score = 0;
    int right_score = 0;

    while (!WindowShouldClose()) {
        float32 dt = GetFrameTime();
        if (dt > 0.033) { dt = 0.033; }   // a stalled frame mustn't skip the spark through a paddle

        left.y = steer(left.y, KEY_W, KEY_S, dt);
        right.y = steer(right.y, KEY_UP, KEY_DOWN, dt);

        stone.y += stone_speed * dt;
        if (stone.y < 120.0 && stone_speed < 0.0) { stone_speed = -stone_speed; }
        if (stone.y > 360.0 && stone_speed > 0.0) { stone_speed = -stone_speed; }

        bool over = left_score == WIN_SCORE || right_score == WIN_SCORE;
        if (over) {
            if (IsKeyPressed(KEY_SPACE)) {
                left_score = 0;
                right_score = 0;
                wait = 1.0;
            }
        } else if (wait > 0.0) {
            wait -= dt;
        } else {
            spark.x += vx * dt;
            spark.y += vy * dt;

            if (spark.y < 9.0 && vy < 0.0) { vy = -vy; }
            if (spark.y > 471.0 && vy > 0.0) { vy = -vy; }

            // bounce off the stone, only while heading into it
            float32 dx = spark.x - stone.x;
            float32 dy = spark.y - stone.y;
            float32 dist = dx * dx + dy * dy;
            float32 into = vx * dx + vy * dy;
            if (dist < 1225.0 && into < 0.0) {
                vx -= 2.0 * into * dx / dist;
                vy -= 2.0 * into * dy / dist;
                // never leave the spark drifting almost straight up and down
                if (vx >= 0.0 && vx < 180.0) { vx = 180.0; }
                if (vx < 0.0 && vx > -180.0) { vx = -180.0; }
            }

            bool hit_left = vx < 0.0 && CheckCollisionCircleRec(spark, 9.0, left);
            bool hit_right = vx > 0.0 && CheckCollisionCircleRec(spark, 9.0, right);
            if (hit_left || hit_right) {
                heat += 1;
                float32 speed = 300.0;
                int i = 0;
                while (i < heat && speed < 700.0) {
                    speed += 30.0;
                    i += 1;
                }
                float32 middle = left.y + 45.0;
                if (hit_right) { middle = right.y + 45.0; }
                vy = (spark.y - middle) * 8.0;   // edge hits leave at a steeper angle
                vx = speed;
                if (hit_right) { vx = -speed; }
            }

            if (spark.x < 0.0 || spark.x > 800.0) {
                if (spark.x < 0.0) {
                    right_score += 1;
                    vx = -300.0;
                } else {
                    left_score += 1;
                    vx = 300.0;
                }
                spark.x = 400.0;
                spark.y = 60.0;
                vy = cast<float32>(GetRandomValue(80, 220));
                heat = 0;
                wait = 1.0;
            }
        }

        int warmth = 220 - heat * 25;
        if (warmth < 40) { warmth = 40; }
        Color ember = Color { r: 255, g: cast<uint8>(warmth), b: 60, a: 255 };

        BeginDrawing();
        ClearBackground(night);
        if (!over) { DrawCircleV(stone, 26.0, rock); }
        DrawRectangleRec(left, moss);
        DrawRectangleRec(right, dusk);
        DrawCircleV(spark, 9.0, ember);
        str l = "{{left_score}}";
        str r = "{{right_score}}";
        DrawText(l, 320, 20, 40, moss);
        DrawText(r, 460, 20, 40, dusk);
        if (over) {
            str winner = "MOSS WINS";
            if (right_score == WIN_SCORE) { winner = "DUSK WINS"; }
            DrawText(winner, 400 - MeasureText(winner, 40) / 2, 150, 40, ember);
            DrawText("press space to play again", 400 - MeasureText("press space to play again", 20) / 2, 420, 20, rock);
        }
        EndDrawing();
    }
    CloseWindow();
}
