// How smoothly another player is shown (online_playback.h), without a game: a player who stands, runs and stands,
// whose game now and then stops for a moment, over an uneven line. Counts frames shown wrong while they run.
//   toolchain/llvm-mingw/bin/x86_64-w64-mingw32-clang++ -std=c++20 -O2 -static -Isrc/runtime/src tools/playback_test.cpp -o playback_test.exe
#include "online/online_playback.h"
#include <cmath>
#include <cstdio>
#include <deque>
#include <random>
#include <vector>
using namespace OnlinePlayback;
struct Out { double jerky = 0, back = 0, behind = 0; int frames = 0; };
struct Packet { double due; uint32_t seq; double x; };

// sendAll: a packet every frame (as before protocol 21); fresh: the playback now in use.
static Out Run(bool sendAll, bool fresh, double jitterMs, double loss, double stallMs, double fps, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> u(0, 1);
    const int kFrames = 60 * 180;
    std::vector<double> xs, when;   // the sender's place and time at each of its frames
    double x = 0, clock = 1000;
    std::deque<Packet> line;
    uint32_t sentSeq = 0;
    double sentX = -1;
    for (int f = 0; f < kFrames; ++f) {
        const int phase = f % 720;
        const bool run = phase >= 400;   // stands 6.7 s, runs 5.3 s
        if (run) x += 3.0;
        clock += 1000.0 / fps;
        if (f % 1440 == 300) clock += stallMs;   // (a level loading, a stall)
        xs.push_back(x);
        when.push_back(clock);
        if (sendAll || x != sentX || f - sentSeq >= 4) {
            sentSeq = f; sentX = x;
            if (u(rng) >= loss) line.push_back({clock + 40 + u(rng) * jitterMs, static_cast<uint32_t>(f), x});
        }
    }
    // Played back: 60 frames a second here, their times a little uneven.
    std::deque<Packet> have;   // newest first
    double oldOffset = 0;
    bool any = false;
    ArrivalClock ac;
    PlayClock pc;
    Out o;
    double last = 0, lastT = 0;
    uint32_t frame = 0;
    std::vector<Packet> pending(line.begin(), line.end());
    std::sort(pending.begin(), pending.end(), [](const Packet& a, const Packet& b) { return a.due < b.due; });
    size_t next = 0;
    for (double t0 = 1200; t0 < clock; t0 += kFrameMs) {
        const double now = t0 + u(rng) * 4;
        ++frame;
        while (next < pending.size() && pending[next].due <= now) {
            const Packet& p = pending[next++];
            if (!have.empty() && p.seq <= have.front().seq) continue;
            const double off = p.due - p.seq * kFrameMs;
            if (!any) oldOffset = off; else if (off < oldOffset) oldOffset = off; else oldOffset += (off - oldOffset) * 0.002;
            any = true;
            ac.Add(p.due, p.seq);
            have.push_front(p);
            if (have.size() > (fresh ? 16u : 8u)) have.pop_back();
        }
        if (have.size() < 2) continue;
        const double t = fresh ? pc.At(frame, now, ac.offsetMs, ac.DelayMs(), have.front().seq)
                               : (now - oldOffset - 70.0) / kFrameMs;
        double shown = have.back().x;
        if (t >= have.front().seq) shown = have.front().x;
        else for (size_t i = 1; i < have.size(); ++i) if (have[i].seq <= t) {
            const double k = (t - have[i].seq) / (have[i - 1].seq - have[i].seq);
            shown = have[i].x + (have[i - 1].x - have[i].x) * k;
            break;
        }
        const double step = shown - last;
        const int phase = static_cast<int>(have.front().seq) % 720;
        if (phase > 425 && phase < 715 && now > 4000) {   // running: 3 a frame is smooth
            ++o.frames;
            if (std::fabs(step - 3.0) > 1.2) ++o.jerky;
            if (step < -0.01) ++o.back;
            o.behind += (have.front().seq - std::min<double>(t, have.front().seq)) * kFrameMs;
        }
        last = shown;
        lastT = t;
    }
    (void)lastT;
    return o;
}

int main() {
    int failures = 0;
    struct Case { const char* name; double jitter, loss, stall, fps; } cases[] = {
        {"same PC", 16, 0, 0, 60}, {"same PC, 59.94 fps", 16, 0, 0, 59.94}, {"same PC, 59.8 fps", 16, 0, 0, 59.8},
        {"same PC, 150 ms stalls", 16, 0, 150, 59.94}, {"same PC, 400 ms stalls", 16, 0, 400, 59.94},
        {"wifi, 150 ms stalls", 30, 0.02, 150, 59.94}, {"bad line, 400 ms", 60, 0.05, 400, 59.94}, {"slow game, 57 fps", 16, 0, 0, 57}};
    for (const Case& c : cases) {
        const Out a = Run(true, false, c.jitter, c.loss, c.stall, c.fps, 1), b = Run(false, false, c.jitter, c.loss, c.stall, c.fps, 1),
                  n = Run(false, true, c.jitter, c.loss, c.stall, c.fps, 1);
        auto pc = [](const Out& o, double v) { return 100.0 * v / std::max(1, o.frames); };
        std::printf("%-24s jerky frames: before the traffic change %5.1f%%, since %5.1f%%, now %5.1f%%   (back %.1f/%.1f/%.1f%%, behind %.0f/%.0f/%.0f ms)\n",
                    c.name, pc(a, a.jerky), pc(b, b.jerky), pc(n, n.jerky), pc(a, a.back), pc(b, b.back), pc(n, n.back),
                    a.behind / a.frames, b.behind / b.frames, n.behind / n.frames);
        if (n.jerky > a.jerky + 0.01 * a.frames || n.back > 0 || pc(n, n.jerky) > 5.0) { ++failures; std::printf("FAIL %s\n", c.name); }
    }
    std::printf("%d failures\n", failures);
    return failures;
}
