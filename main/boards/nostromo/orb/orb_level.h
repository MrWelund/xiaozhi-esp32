// Уровень громкости из PCM. Пишет аудиозадача, читает задача рендера, без блокировок.
#pragma once
#include <atomic>
#include <cmath>
#include <cstdint>

namespace nostromo::orb {

class LevelMeter {
public:
    // floor_db..ceil_db (dBFS) отображаются в 0..1.
    LevelMeter(float floor_db, float ceil_db) : floor_db_(floor_db), ceil_db_(ceil_db) {}

    void Feed(const int16_t* pcm, int samples, uint32_t now_ms) {
        if (pcm == nullptr || samples <= 0) return;
        int64_t sum = 0, sq = 0;
        for (int i = 0; i < samples; ++i) {
            sum += pcm[i];
            sq += static_cast<int32_t>(pcm[i]) * pcm[i];
        }
        const float mean = static_cast<float>(sum) / samples;  // убрать постоянную составляющую
        const float var = static_cast<float>(sq) / samples - mean * mean;
        const float db = 10.0f * log10f((var > 1.0f ? var : 1.0f) / (32768.0f * 32768.0f));
        float v = (db - floor_db_) / (ceil_db_ - floor_db_);
        v = v < 0 ? 0 : v > 1 ? 1 : v;
        level_.store(v, std::memory_order_relaxed);
        stamp_.store(now_ms, std::memory_order_relaxed);
    }

    // Если данных давно нет, уровень равен нулю.
    float Get(uint32_t now_ms) const {
        if (now_ms - stamp_.load(std::memory_order_relaxed) > 150) return 0.0f;
        return level_.load(std::memory_order_relaxed);
    }

private:
    const float floor_db_, ceil_db_;
    std::atomic<float> level_{0.0f};
    std::atomic<uint32_t> stamp_{0};
};

inline LevelMeter& MicMeter() { static LevelMeter m(-50.0f, -12.0f); return m; }
inline LevelMeter& SpeakerMeter() { static LevelMeter m(-40.0f, -8.0f); return m; }

}  // namespace nostromo::orb
