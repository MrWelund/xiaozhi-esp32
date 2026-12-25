#include "halo_canvas.h"

#include <algorithm>
#include <cstdlib>

namespace nostromo::halo {

Canvas::Canvas(uint16_t* pixels, int16_t width, int16_t height)
    : pixels_(pixels), width_(width), height_(height) {}

void Canvas::MarkDamage(int x, int y) {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) return;
    if (damage_.Empty()) {
        damage_ = {static_cast<int16_t>(x), static_cast<int16_t>(y),
                   static_cast<int16_t>(x), static_cast<int16_t>(y)};
        return;
    }
    damage_.x1 = std::min(damage_.x1, static_cast<int16_t>(x));
    damage_.y1 = std::min(damage_.y1, static_cast<int16_t>(y));
    damage_.x2 = std::max(damage_.x2, static_cast<int16_t>(x));
    damage_.y2 = std::max(damage_.y2, static_cast<int16_t>(y));
}

Rect Canvas::Clip(Rect rect) const {
    rect.x1 = std::max<int16_t>(0, rect.x1);
    rect.y1 = std::max<int16_t>(0, rect.y1);
    rect.x2 = std::min<int16_t>(width_ - 1, rect.x2);
    rect.y2 = std::min<int16_t>(height_ - 1, rect.y2);
    return rect;
}

void Canvas::PutPixel(int x, int y, uint16_t color) {
    if (pixels_ == nullptr || x < 0 || y < 0 || x >= width_ || y >= height_) return;
    pixels_[static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x)] = color;
    MarkDamage(x, y);
}

void Canvas::Clear(uint16_t color) {
    if (pixels_ == nullptr || width_ <= 0 || height_ <= 0) return;
    std::fill(pixels_, pixels_ + static_cast<size_t>(width_) * height_, color);
    damage_ = {0, 0, static_cast<int16_t>(width_ - 1), static_cast<int16_t>(height_ - 1)};
}

void Canvas::FillRect(Rect rect, uint16_t color) {
    if (pixels_ == nullptr) return;
    rect = Clip(rect);
    if (rect.Empty()) return;
    for (int y = rect.y1; y <= rect.y2; ++y) {
        auto* row = pixels_ + static_cast<size_t>(y) * width_;
        std::fill(row + rect.x1, row + rect.x2 + 1, color);
    }
    if (damage_.Empty()) damage_ = rect;
    else {
        damage_.x1 = std::min(damage_.x1, rect.x1);
        damage_.y1 = std::min(damage_.y1, rect.y1);
        damage_.x2 = std::max(damage_.x2, rect.x2);
        damage_.y2 = std::max(damage_.y2, rect.y2);
    }
}

void Canvas::DrawLine(int x0, int y0, int x1, int y1, uint16_t color) {
    const int dx = std::abs(x1 - x0);
    const int sx = x0 < x1 ? 1 : -1;
    const int dy = -std::abs(y1 - y0);
    const int sy = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    for (;;) {
        PutPixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        const int twice = 2 * error;
        if (twice >= dy) { error += dy; x0 += sx; }
        if (twice <= dx) { error += dx; y0 += sy; }
    }
}

void Canvas::DrawCircle(int cx, int cy, int radius, uint16_t color, uint8_t thickness) {
    if (radius <= 0 || thickness == 0) return;
    const int inner = std::max(0, radius - static_cast<int>(thickness) + 1);
    int x = radius;
    int y = 0;
    int error = 1 - x;
    while (x >= y) {
        const int points[8][2] = {
            {cx + x, cy + y}, {cx + y, cy + x}, {cx - y, cy + x}, {cx - x, cy + y},
            {cx - x, cy - y}, {cx - y, cy - x}, {cx + y, cy - x}, {cx + x, cy - y}
        };
        for (const auto& p : points) {
            const int dx = p[0] - cx;
            const int dy = p[1] - cy;
            const int distance2 = dx * dx + dy * dy;
            if (distance2 >= inner * inner) PutPixel(p[0], p[1], color);
        }
        ++y;
        if (error < 0) error += 2 * y + 1;
        else { --x; error += 2 * (y - x) + 1; }
    }
}

} // namespace nostromo::halo
