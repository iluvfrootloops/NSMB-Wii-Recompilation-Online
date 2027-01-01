// Checks online_protocol.h's messages without a game: a player's state sent in parts over a line that loses and
// delays packets comes out whole at the other end; events and entities come out as they went in.
//   toolchain/llvm-mingw/bin/x86_64-w64-mingw32-clang++ -std=c++20 -O2 -static -Isrc/runtime/src tools/protocol_test.cpp -o protocol_test.exe
#include "online/online_protocol.h"
#include <cmath>
#include <cstdio>
#include <deque>
#include <random>
#include <vector>
using namespace OnlineProto;
static int failures = 0;
static void Check(bool ok, const char* what) { std::printf("%s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) ++failures; }

int main() {
    std::mt19937 rng(7);
    auto chance = [&](double p) { return std::uniform_real_distribution<>(0, 1)(rng) < p; };
    StateSender tx;
    StateMerge rx;
    struct Late { uint32_t due; std::vector<uint8_t> data; };
    std::deque<Late> line;
    std::vector<PlayerState> truth;
    PlayerState s;
    s.course = kNoCourse;
    s.stageFrames = 0x1234;
    uint64_t bytes = 0, packets = 0, stoodPackets = 0, stoodFrames = 0;
    double worstCam = 0, worstPos = 0;
    int badClock = 0, badSound = 0, badCore = 0, badAuto = 0, taken = 0, overflow = 0, soundsLost = 0;
    uint16_t heard = 0;
    bool heardAny = false;
    constexpr uint32_t kFrames = 36000;   // ten minutes
    for (uint32_t f = 1; f <= kFrames; ++f) {
        s.seq = f;
        const uint32_t phase = (f / 300) % 4;   // on the map, running, standing, paused
        if (f % 6000 == 600) { s.course = 3; s.area = 0; s.timer = 500 * 4096; s.stageFrames = 1; }
        if (f % 6000 == 5400) { s.course = kNoCourse; s.timer = 0; s.stageFrames = 0x1234; s.timerStep = 0; s.stageStep = 0; }
        if (s.course != kNoCourse) {
            s.timerStep = 0; s.stageStep = 1; s.stageFrames += 1;
            if (phase != 3) { s.timer -= 68; s.timerStep = 68; }
            if (phase == 1) {
                s.pos[0] += 3.1f; s.pos[1] = std::sin(f * 0.1f) * 40; s.speed[0] = 3.1f; s.rot[1] += 11;
                s.cam[0] += 3.1f; s.cam[2] = 640; s.cam[3] = 360; s.scroll[0] = s.pos[0] + 20;
                s.autoRan++; s.autoPos[0] += 1.0f;
                if (chance(0.03)) { ++s.soundCount; for (int i = 3; i > 0; --i) s.sound[i] = s.sound[i - 1]; s.sound[0] = static_cast<uint16_t>(rng() | 1); }
                if (chance(0.01)) s.autoNode++;
            } else s.speed[0] = 0;
            if (phase != 3) s.animFrame = std::fmod(s.animFrame + 1.0f, 60.0f);
        }
        truth.push_back(s);
        if (phase == 2 && f % 300 > 20) ++stoodFrames;
        if (tx.Due(s, false)) {
            Writer w;
            w.Header(kState);
            tx.Write(w, s, false);
            if (w.overflow) ++overflow;
            bytes += w.size;
            ++packets;
            if (phase == 2 && f % 300 > 20) ++stoodPackets;
            if (!chance(0.10)) line.push_back({f + 3 + (chance(0.05) ? 4u : 0u), {w.data, w.data + w.size}});
        }
        for (size_t i = 0; i < line.size();) {
            if (line[i].due > f) { ++i; continue; }
            Reader r(line[i].data.data(), line[i].data.size());
            r.Header();
            if (rx.Take(r) && rx.Whole()) {
                ++taken;
                const PlayerState& a = rx.state;
                const PlayerState& b = truth[a.seq - 1];
                worstPos = std::max<double>(worstPos, std::fabs(a.pos[0] - b.pos[0]) + std::fabs(a.pos[1] - b.pos[1]));
                if (a.course != b.course || a.anim != b.anim || a.animFrame != b.animFrame || a.flags != b.flags) ++badCore;
                worstCam = std::max<double>(worstCam, std::fabs(a.cam[0] - b.cam[0]));
                if (std::llabs(static_cast<long long>(a.timer) - static_cast<long long>(b.timer)) > 0x400 || a.stageFrames != b.stageFrames) ++badClock;
                if (a.soundCount != b.soundCount) ++badSound;
                if (heardAny && static_cast<uint16_t>(a.soundCount - heard) > kStateSounds) ++soundsLost;
                heard = a.soundCount; heardAny = true;
                if (a.autoNode != b.autoNode || std::fabs(a.autoPos[0] - b.autoPos[0]) > 40) ++badAuto;
            }
            line.erase(line.begin() + static_cast<long>(i));
        }
    }
    const double before = 194.0 * kFrames;
    std::printf("states: %llu packets, %.1f KB/s with %.0f%% of the frames; before: %.1f KB/s\n", (unsigned long long)packets,
                bytes / 600.0 / 1024, 100.0 * packets / kFrames, before / 600.0 / 1024);
    std::printf("taken %d, worst place %.3f, worst camera %.1f px, clock off %d, sound count late %d, auto-scroll off %d\n", taken, worstPos,
                worstCam, badClock, badSound, badAuto);
    Check(overflow == 0, "no state is too big for a packet");
    Check(badCore == 0 && worstPos < 0.02, "place, animation and flags are always the sender's own");
    Check(worstCam < 120, "the camera is never far behind");
    Check(badClock * 1000 < taken * 5, "the clocks run on right by themselves (99.5% with 10% loss)");
    Check(soundsLost == 0, "no sound is lost");
    Check(badSound * 1000 < taken * 5, "sounds come at once (99.5%)");
    Check(badAuto * 1000 < taken * 10, "the auto-scroll is right (99%)");
    Check(stoodPackets * 3 <= stoodFrames + 60, "standing still: a third of the packets or fewer");
    // a newcomer sees nothing before it has everything
    { StateMerge late; Writer w; w.Header(kState); WriteState(w, s, 0); Reader r(w.data, w.size); r.Header(); Check(late.Take(r) && !late.Whole(), "a state in part is not taken for a whole one"); }
    // events
    {
        static ReliableOut out; static ReliableIn in;
        std::vector<Event> sent, got;
        for (int i = 0; i < 500; ++i) {
            Event e; e.type = static_cast<uint8_t>(1 + rng() % 12); e.course = static_cast<uint16_t>(rng());
            uint32_t* v[10] = {&e.a, &e.b, &e.c, &e.d, &e.e, &e.f, &e.g, &e.h, &e.i, &e.j};
            for (auto* x : v) if (chance(0.4)) *x = rng();
            sent.push_back(e); out.Push(e);
        }
        bool fits = true;
        for (int round = 0; round < 500 && out.count > 0; ++round) {
            Writer w; w.Header(kEvents); out.Write(w, 0); fits = fits && !w.overflow;
            if (chance(0.3)) continue;
            Reader r(w.data, w.size); r.Header(); in.Read(r, [&](const Event& e) { got.push_back(e); }); fits = fits && !r.bad;
            out.Ack(in.applied);
        }
        bool same = sent.size() == got.size();
        for (size_t i = 0; same && i < sent.size(); ++i) same = std::memcmp(&sent[i], &got[i], sizeof(Event)) == 0;
        Check(fits, "event packets fit"); Check(same, "500 events arrive whole, once, in order over a line losing 30%");
        Writer one; WriteEvent(one, Event{kEvStarCoin, 0, 1, 2}); std::printf("a star coin: %zu bytes (was 44)\n", one.size);
    }
    // entities
    {
        EntityState e; e.key = 0x0000001400500060ull; e.pos[0] = 80; e.speed[0] = -1; e.flags = kEntGoX; e.gen = 4; e.state = 0x80B19570;
        EntityState y = e; y.key |= 0xFDull << 56; y.anim = 12; y.animFrame = 7.5f; y.animRate = 256;
        Writer w; WriteEntity(w, e); const size_t small = w.size; WriteEntity(w, y); const size_t big = w.size - small;
        Reader r(w.data, w.size); const EntityState a = ReadEntity(r), b = ReadEntity(r);
        Check(!r.bad && r.pos == w.size && a.key == e.key && a.gen == 4 && a.anim == 0xFFFF && b.anim == 12 && b.animFrame == 7.5f && b.gen == 4, "entities arrive whole");
        Check(small == 34 && big == kEntityMost, "an enemy takes 34 bytes, a Yoshi 42");
    }
    std::printf("%d failure(s)\n", failures);
    return failures != 0;
}
