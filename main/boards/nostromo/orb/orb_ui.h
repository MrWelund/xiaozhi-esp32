// Энергетическое кольцо и часы для круглого дисплея 240x240 (ESP32-S3 + PSRAM).
// Рисует кадр RGB565 в PSRAM; вывод на панель делает orb_renderer.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <esp_heap_caps.h>

#include "orb_font.h"
#include "orb_state.h"

class OrbUI {
public:
  static const int W = 240, H = 240;
  uint16_t *frame = nullptr;

  static constexpr size_t PSRAM_BYTES = W * H * 2 + W * H * 2 + W * H;

  OrbUI() = default;
  ~OrbUI() { end(); }
  OrbUI(const OrbUI &) = delete;
  OrbUI &operator=(const OrbUI &) = delete;

  void end() {
    heap_caps_free(frame);             // free(NULL) допустим
    heap_caps_free(rad);
    heap_caps_free(ang);
    frame = nullptr;
    rad = nullptr;
    ang = nullptr;
  }

  bool begin() {                       // при сбое освобождает всё выделенное
    if (frame) return true;
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    frame = static_cast<uint16_t*>(heap_caps_malloc(W * H * 2, caps));
    rad   = static_cast<uint16_t*>(heap_caps_malloc(W * H * 2, caps));
    ang   = static_cast<uint8_t*>(heap_caps_malloc(W * H, caps));
    if (!frame || !rad || !ang) {
      end();
      return false;
    }
    for (int y = 0, i = 0; y < H; y++)
      for (int x = 0; x < W; x++, i++) {
        float dx = x - 119.5f, dy = y - 119.5f;
        rad[i] = (uint16_t)(sqrtf(dx*dx + dy*dy) * 4 + 0.5f);
        ang[i] = (uint8_t)(int)((atan2f(dy, dx) + 3.14159265f) * 40.7436f);
      }
    return true;
  }

  // t: секунды; level: сглаженная громкость 0..1 (микрофон или динамик).
  void render(OrbState s, float t, float level) {
    float dt = t - last_t;
    last_t = t;
    if (dt < 0 || dt > 0.2f) dt = 0.033f;

    static const float target[5][3] = {
      {40, 135, 255},   // ожидание
      {0, 220, 200},    // слушает: бирюзовый
      {255, 140, 50},   // думает: тёплый, как точки
      {255, 140, 50},   // говорит: тёплый
      {255, 35, 45},    // ошибка
    };
    const float k = 1.0f - expf(-dt / 0.15f);
    for (int i = 0; i < 3; i++) col[i] += (target[s][i] - col[i]) * k;
    think += ((s == ORB_THINK ? 1.0f : 0.0f) - think) * k;

    calm += ((s == ORB_IDLE ? 1.0f : 0.0f) - calm) * k;

    float goal = 0;
    if (s == ORB_IDLE) goal = (1.0f - cosf(t * 1.5707963f)) * 0.5f;
    else if (s == ORB_LISTEN || s == ORB_SPEAK) goal = clamp01(level);
    else if (s == ORB_FAULT) goal = 0.5f + 0.5f * sinf(t * 5.0f);
    // Плавный переход при смене режима; громкость уже сглажена огибающей.
    blend += (1.0f - blend) * k;
    if (s != last_state) { from_b = b; blend = 0; last_state = s; }
    b = from_b + (goal - from_b) * blend;

    buildRadial();
    for (int y = 0, i = 0; y < H; y++)
      for (int x = 0; x < W; x++, i++)
        frame[i] = lut[((y & 1) << 1) | (x & 1)][rad[i] < LUT_N ? rad[i] : LUT_N - 1];

    if (think > 0.01f) drawArcs(t);
    if (calm > 0.01f) drawDots(t);
  }

  void drawStatusIcons(bool wifi_ok) {
    const uint8_t w = wifi_ok ? 255 : 80;
    for (int y = 42; y <= 58; y++)          // Wi-Fi: точка и две дуги
      for (int x = 94; x <= 118; x++) {
        float dx = x - 106.0f, dy = y - 56.0f;
        float d = sqrtf(dx*dx + dy*dy);
        float a = clamp01(2.0f - d);
        if (-dy >= fabsf(dx) * 0.9f)
          for (float r = 5.0f; r <= 10.0f; r += 5.0f) a = fmaxf(a, clamp01(1.4f - fabsf(d - r)));
        if (a > 0) blendPixel(x, y, w, w, w, a);
      }
    for (int x = 124; x <= 141; x++) { blendPixel(x, 47, 255, 255, 255, 1); blendPixel(x, 56, 255, 255, 255, 1); }
    for (int y = 48; y <= 55; y++) { blendPixel(124, y, 255, 255, 255, 1); blendPixel(141, y, 255, 255, 255, 1); }
    for (int y = 49; y <= 54; y++)
      for (int x = 126; x <= 139; x++) blendPixel(x, y, 255, 255, 255, 1);
    for (int y = 50; y <= 53; y++) { blendPixel(142, y, 255, 255, 255, 1); blendPixel(143, y, 255, 255, 255, 1); }
  }

  // Часы и дата в центре. wday: 0 = воскресенье, month: 1..12.
  void drawClock(int hour, int min, int wday, int day, int month, bool colon = true) {
    static const char *const WD[7] = {"ВС","ПН","ВТ","СР","ЧТ","ПТ","СБ"};
    static const char *const MN[12] = {"ЯНВ","ФЕВ","МАР","АПР","МАЯ","ИЮН","ИЮЛ","АВГ","СЕН","ОКТ","НОЯ","ДЕК"};
    char tm[6], dt[32];
    snprintf(tm, sizeof tm, "%02u:%02u", (unsigned)hour % 100, (unsigned)min % 100);
    snprintf(dt, sizeof dt, "%s, %u %s", WD[(unsigned)wday % 7], (unsigned)day % 100,
             MN[(unsigned)(month - 1) % 12]);
    // Ширина считается с двоеточием, чтобы цифры не прыгали при мигании.
    text(dt, orbDate, sizeof orbDate / sizeof orbDate[0], orbDate_px, 102, -1);
    text(tm, orbTime, sizeof orbTime / sizeof orbTime[0], orbTime_px, 150, colon ? -1 : 2);
  }

private:
  static const int LUT_N = 680;       // радиус в четвертях пикселя
  static constexpr float R = 110.0f;

  static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

  void buildRadial() {
    static const float bayer[4] = {0.125f, 0.625f, 0.875f, 0.375f};
    const float depth = 20.0f + 60.0f * b;
    const float alpha = 0.45f + 0.4f * b;
    const float glow = (1.0f - think) * (1.0f - calm);   // в ожидании кольца нет
    for (int i = 0; i < LUT_N; i++) {
      const float r = i * 0.25f;
      float a = 0;
      if (r <= R) {                         // свечение внутрь, гаснет без границы
        const float u = (R - r) / depth;
        if (u < 1) a = alpha * (1 - u) * (1 - u);
      } else {                              // слабый внешний ореол
        a = (0.25f + 0.2f * b) * expf(-(r - R) / 3.5f);
      }
      a *= glow;
      const float d = fabsf(r - R);
      const float line = clamp01(1.75f - d) * (glow + 0.25f * think * (1.0f - calm));   // 2,5 px
      const float white = clamp01(1.0f - d) * (0.4f + 0.5f * b) * 0.8f * glow;
      float c[3];
      for (int n = 0; n < 3; n++) {
        c[n] = col[n] * a;
        c[n] += (col[n] - c[n]) * line;
        c[n] += (255 - c[n]) * white;
      }
      for (int q = 0; q < 4; q++) {         // дизеринг против ступеней RGB565
        int rr = (int)(c[0] * 31 / 255 + bayer[q]);
        int gg = (int)(c[1] * 63 / 255 + bayer[q]);
        int bb = (int)(c[2] * 31 / 255 + bayer[q]);
        lut[q][i] = (uint16_t)((rr << 11) | (gg << 5) | bb);
      }
    }
  }

  float random01() {                        // xorshift32
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return (seed >> 8) / 16777216.0f;
  }

  void softDisc(float cx, float cy, float rr, int R8, int G8, int B8, float alpha) {
    const float inv = 1.0f / (rr * rr);
    for (int y = (int)(cy - rr); y <= (int)(cy + rr) + 1; y++)
      for (int x = (int)(cx - rr); x <= (int)(cx + rr) + 1; x++) {
        const float dx = x - cx, dy = y - cy;
        const float u = 1.0f - (dx * dx + dy * dy) * inv;     // размытый край
        if (u > 0) blendPixel(x, y, R8, G8, B8, u * u * alpha);
      }
  }

  // Ожидание: точки мягко загораются и долго угасают в зоне свечения.
  void drawDots(float t) {
    for (Dot &d : dots) {
      float age = t - d.t0;
      if (age > d.life || age < -1.0f) {
        const bool stale = age > d.life + 1.0f || age < -1.0f;  // первый кадр или возврат в ожидание
        const float u = random01(), a = random01() * 6.2831853f;
        const float r = 111.0f - 60.0f * u * u;                  // гуще у края
        d.x = 119.5f + r * cosf(a);
        d.y = 119.5f + r * sinf(a);
        d.size = 0.7f + 1.3f * random01();
        d.peak = 0.75f + 0.25f * (r - 51.0f) / 60.0f;
        d.life = 5.0f + 4.0f * random01();
        d.t0 = stale ? t - random01() * d.life : t;
        age = t - d.t0;
      }
      if (age < 0) continue;
      float v = age / 1.0f;                                      // мягкое появление за 1 с
      v = v * v * (3.0f - 2.0f * v);
      if (age >= 1.0f) {
        const float left = clamp01(1.0f - (age - 1.0f) / (d.life - 1.0f));
        v = left * left;                                         // медленный спад
      }
      const float alpha = v * d.peak * calm;
      if (alpha < 0.02f) continue;
      softDisc(d.x, d.y, d.size * 6.0f, 255, 140, 50, alpha * 0.7f);
      softDisc(d.x, d.y, d.size * 2.6f, 255, 222, 170, alpha);
      softDisc(d.x, d.y, d.size * 1.5f, 255, 248, 230, alpha);   // светлое ядро
    }
  }

  void drawArcs(float t) {                  // три дуги с хвостами, оборот 2 с
    const float rot = fmodf(t * 0.5f, 1.0f);
    for (int a = 0; a < 256; a++) {
      float p = a * 3.0f / 256.0f - rot * 3.0f;
      p -= floorf(p);
      arc[a] = p > 0.25f ? (p - 0.25f) / 0.75f : p < 0.02f ? 1.0f - p / 0.02f : 0.0f;
    }
    for (int y = 0, i = 0; y < H; y++)
      for (int x = 0; x < W; x++, i++) {
        const int d4 = (int)rad[i] - (int)(R * 4);
        if (d4 < -32 || d4 > 32) continue;
        const float v = arc[ang[i]];
        if (v <= 0) continue;
        const float d = fabsf(d4 * 0.25f);
        const float core = clamp01(1.0f + 2.0f * v - d);            // толщина до 5 px
        const float halo = clamp01(1.0f - d / (2.0f + 5.0f * v));   // мягкое свечение
        const float a = fmaxf(core * sqrtf(v), halo * 0.45f * v);
        if (a <= 0) continue;
        const float w = v > 0.9f ? (v - 0.9f) * 7.0f : 0.0f;
        blendPixel(x, y, (int)(col[0] + (255 - col[0]) * w), (int)(col[1] + (255 - col[1]) * w),
                   (int)(col[2] + (255 - col[2]) * w), a * think);
      }
  }

  void blendPixel(int x, int y, int R8, int G8, int B8, float alpha) {
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    const int al = (int)(clamp01(alpha) * 255);
    const uint16_t p = frame[y * W + x];
    int r = (p >> 8) & 0xF8, g = (p >> 3) & 0xFC, bl = (p << 3) & 0xF8;
    r  += (R8 - r)  * al / 255;
    g  += (G8 - g)  * al / 255;
    bl += (B8 - bl) * al / 255;
    frame[y * W + x] = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (bl >> 3);
  }

  static int nextCp(const char *&s) {       // UTF-8: ASCII и двухбайтовые
    const uint8_t c = (uint8_t)*s++;
    if (c < 0x80 || !*s) return c;
    return ((c & 0x1F) << 6) | ((uint8_t)*s++ & 0x3F);
  }

  static const OrbGlyph *find(const OrbGlyph *f, int n, int cp) {
    for (int i = 0; i < n; i++)
      if (f[i].cp == cp) return &f[i];
    return nullptr;
  }

  // base: базовая линия; hide: номер невидимого символа или -1.
  void text(const char *s, const OrbGlyph *f, int n, const uint8_t *px, int base, int hide) {
    int total = 0;
    for (const char *c = s; *c;) {
      const OrbGlyph *g = find(f, n, nextCp(c));
      if (g) total += g->adv;
    }
    int x = 120 - total / 2, index = 0;
    for (const char *c = s; *c; index++) {
      const OrbGlyph *g = find(f, n, nextCp(c));
      if (!g) continue;
      if (index != hide)
        for (int j = 0; j < g->h; j++)
          for (int i = 0; i < g->w; i++) {
            const int al = px[g->off + j * g->w + i];
            if (al) blendPixel(x + g->x + i, base + g->y + j, 255, 255, 255, al / 255.0f);
          }
      x += g->adv;
    }
  }

  struct Dot { float x, y, size, peak, life, t0 = -100.0f; };
  Dot       dots[70] = {};
  uint32_t  seed = 0x6E6F7374;
  float     calm = 1;
  uint16_t *rad = nullptr;
  uint8_t  *ang = nullptr;
  uint16_t  lut[4][LUT_N];
  float     arc[256];
  float     col[3] = {40, 135, 255};
  float     think = 0, b = 0, from_b = 0, blend = 1, last_t = 0;
  OrbState  last_state = ORB_IDLE;
};
