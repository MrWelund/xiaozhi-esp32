#pragma once

#include <cstddef>
#include <cstdint>

namespace nostromo::halo {

struct Rect {
    int16_t x1 = 0;
    int16_t y1 = 0;
    int16_t x2 = -1;
    int16_t y2 = -1;

    bool Empty() const { return x2 < x1 || y2 < y1; }
};

// RGB565 software canvas. The caller owns the framebuffer; no allocations occur
// while drawing. Damage is accumulated so the SPI backend can transfer only
// the changed bounding rectangle (or split it into smaller rectangles later).
class Canvas {
public:
    Canvas(uint16_t* pixels, int16_t width, int16_t height);

    void Clear(uint16_t color);
    void FillRect(Rect rect, uint16_t color);
    void DrawLine(int x0, int y0, int x1, int y1, uint16_t color);
    void DrawCircle(int cx, int cy, int radius, uint16_t color, uint8_t thickness = 1);

    const Rect& Damage() const { return damage_; }
    void ResetDamage() { damage_ = {}; }
    uint16_t* Data() const { return pixels_; }
    int16_t Width() const { return width_; }
    int16_t Height() const { return height_; }

private:
    uint16_t* pixels_;
    int16_t width_;
    int16_t height_;
    Rect damage_{};

    void PutPixel(int x, int y, uint16_t color);
    void MarkDamage(int x, int y);
    Rect Clip(Rect rect) const;
};

} // namespace nostromo::halo
