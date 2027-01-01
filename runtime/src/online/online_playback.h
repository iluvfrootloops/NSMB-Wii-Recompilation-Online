// How another player is played back smoothly: when their game sent what (ArrivalClock, as packets come), and which
// of their frames to show in each of ours (PlayClock). No game or network in it: tools/playback_test.cpp.
#pragma once
#include <algorithm>
#include <cstdint>

namespace OnlinePlayback {

constexpr double kFrameMs = 1000.0 / 60.0;
constexpr double kDelayLeastMs = 70.0;    // shown this far in the past...
constexpr double kDelayMostMs = 130.0;    // ...or further, where packets come unevenly

// The sender's clock, from the last half second's packets: the least (arrival - its frame's time), and how much
// later than that the others came. (By time and not so much a packet: one standing still sends few, and after a
// hitch or a level's loading it took most of a minute to be right again. Until then they moved in jumps.)
struct ArrivalClock {
    static constexpr int kMost = 40;
    static constexpr double kWindowMs = 500.0;
    double at[kMost] = {}, offset[kMost] = {};
    int count = 0, next = 0;
    double offsetMs = 0, lateMs = 0;

    void Add(double now, uint32_t seq) {
        at[next] = now;
        offset[next] = now - seq * kFrameMs;
        next = (next + 1) % kMost;
        count = std::min(count + 1, kMost);
        double least = 1e300, most = -1e300;
        int used = 0;
        for (int i = 0; i < count; ++i) {   // newest first; a few at least, however old
            const int k = (next - 1 - i + kMost) % kMost;
            if (now - at[k] > kWindowMs && used >= 4) break;
            least = std::min(least, offset[k]);
            most = std::max(most, offset[k]);
            ++used;
        }
        // Their game stood still for a moment: all of the last few are later than any before.
        if (count >= 4) {
            double recent = 1e300;
            for (int i = 0; i < 4; ++i) recent = std::min(recent, offset[(next - 1 - i + kMost) % kMost]);
            if (recent - least > 40.0) {
                least = recent;
                count = 4;
                most = least;
                for (int i = 0; i < 4; ++i) most = std::max(most, offset[(next - 1 - i + kMost) % kMost]);
            }
        }
        offsetMs = least;
        // (Late quickly, less late again slowly.)
        const double late = most - least;
        lateMs = late > lateMs ? late : lateMs + (late - lateMs) * 0.02;
    }
    double DelayMs() const { return std::clamp(lateMs + 2.0 * kFrameMs, kDelayLeastMs, kDelayMostMs); }
};

// Which of their frames is shown: one on for each of ours, a little faster or slower towards where it ought to be,
// so that neither uneven packets nor uneven frames here show in how they move. Never back.
struct PlayClock {
    bool on = false;
    uint32_t frame = 0;
    double t = 0;

    double At(uint32_t ourFrame, double now, double offsetMs, double delayMs, uint32_t newestSeq) {
        const double want = (now - offsetMs - delayMs) / kFrameMs;
        if (!on || want - t > 30.0 || t - want > 60.0 || ourFrame < frame || ourFrame - frame > 30) {
            on = true;
            frame = ourFrame;
            return t = want;
        }
        if (ourFrame == frame) return t;
        const uint32_t n = ourFrame - frame;
        frame = ourFrame;
        const double off = want - (t + n);
        const double by = off > 6.0 ? 1.0 : off < -6.0 ? -0.5 : std::clamp(off * 0.05, -0.15, 0.15);
        t += n * (1.0 + by);
        t = std::min(t, std::max(static_cast<double>(newestSeq), t - n * (1.0 + by)));   // (not past what there is)
        return t;
    }
};

}  // namespace OnlinePlayback
