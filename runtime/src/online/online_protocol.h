#pragma once

// Online play over a dedicated server (online/server). Shared by the server and the game client.
//
// Not lockstep: every client runs its own game at its own pace. Over UDP the clients send their own
// player's state (unreliable, newest wins) and world events (reliable, in order, acknowledged). The
// server forwards player states to the room and keeps each course's world events, de-duplicated, so
// a player entering a course late (or again after a miss) gets the world as the others left it.
//
// Wire format: little-endian, fixed-size fields, every read bounds-checked.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace OnlineProto {

constexpr uint32_t kMagic = 0x4C4E4F53u;  // "SONL"
constexpr uint8_t kVersion = 22;
constexpr uint16_t kDefaultPort = 52140;
constexpr int kMaxPlayers = 8;    // a room (the game shows 3 of the others as stand-ins: kPuppetSlots)
constexpr int kPuppetSlots = 4;   // the game's players: ours (0) and 3 stand-ins
constexpr size_t kMaxPacket = 1200;
constexpr size_t kNameLen = 16;
constexpr size_t kRoomLen = 24;
// No packet from a client for this long: it is gone (its stand-in leaves the others' games). A game
// sends its state at least every 250 ms from its own network thread, loading screens included, so this
// is ten missed in a row: a crashed or cut-off game is gone in 2.5 s, not 6.
constexpr uint32_t kTimeoutMs = 2500;
constexpr uint32_t kResendMs = 100;       // unacknowledged reliable events are sent again

enum Type : uint8_t {
    // client -> server
    kHello = 1,    // room[24] name[16]
    kReady = 2,    // u8 ready, u16 proposed course (world << 8 | level), 0xFFFF = none
    kState = 3,    // PlayerState, as WriteState: its core, and those of its other parts that are news
    kEvents = 4,   // u32 ack, u8 count, Event[count]
    kBye = 5,
    kEntities = 6, // u16 course, u8 area, u8 count, EntityState[count]: the things this player simulates
    // server -> client
    kWelcome = 11, // u8 slot
    kReject = 12,  // u8 reason
    kRoom = 13,    // RoomInfo
    kPeerState = 14,  // u8 slot, u32 age ms, PlayerState
    kPeerEvents = 15, // u32 ack, u8 count, Event[count]
    kPeerEntities = 16, // u8 slot, then a kEntities body
};

enum RejectReason : uint8_t { kRoomFull = 1, kBadVersion = 2 };

// The course a player is in: world (0-based) << 8 | level, 0xFFFF outside any course.
constexpr uint16_t kNoCourse = 0xFFFF;

enum EventType : uint8_t {
    kEvKill = 1,        // gone for good (enemy defeated, coin / item taken). A course sprite: a = area << 16 | type,
                        // b = x << 16 | y. A spawned item: a = 0xFE000000 | owner slot, b = its number
    kEvTile = 2,        // a background tile changed (block hit / broken): a = area << 24 | layer << 16, b = x << 16 | y, c = tile
    kEvFlag = 3,        // a switch / event flag: a = flag id, b = 1 on / 0 off
    kEvStart = 4,       // server: every ready player goes into course `course`
    kEvClear = 5,       // a player reached the goal of `course`
    kEvMidway = 6,      // a midway point was taken: a, b, c = dCyuukan_c::setCyuukanData's arguments
    kEvSpawn = 7,       // an item came out (of a block...): a = area << 24 | its number, b = profile << 16 | layer,
                        // c = settings, d / e = x / y (float bits). To late comers with j = 1: made once its runner reports it.
    kEvStarCoin = 9,    // star coin `a` (0-2) of `course` taken: everyone in the course has it (replayed)
    kEvShot = 10,       // a player's fireball (live only): b = profile, c = settings, d/e = x/y (float bits)
    kEvPlayerAct = 11,  // a player does something to another (live, to that player only): a = their slot,
                        // b = what (kAct*), c/d/e = its numbers
    // kEvPlayerAct: b
    // 1-4 Yoshi eats them (1 tongue on, 2 tongue off, 3 in the mouth, 4 spat out): c/d = the Yoshi's key
    // 5 their state set by this player's game (hanging...): c = state, d = 1 the param is this player
    // 6 lifted by this player (a spin next to them): their game lifts them by this player's stand-in
    // 7 let go of (thrown, dropped): c = the state they went to, d = forward speed << 16 | up speed
    //   (each int16, 1/64 units)
    // 10 to the rider: let us out of your Yoshi (c/d = its key): struggling, or not in it here
    // 11 their clown car and this player's hit each other: c/d = the speed theirs is thrown at (float bits)
    kEvPlayerHit = 8,   // a player landed on another (a = that player's slot, b = 1 stomped, 2 ground-pounded).
                        // Only to that player, live: its own game does what happens to it.
    kEvBlockUsed = 12,  // a block used up or broken (dObjBlockMng_c::set_objblock_check), kept and replayed:
                        // a = area << 24 | how << 16, b = x << 16 | -y (whole), c / d = x / y (float bits)
    // (j = 1 on an event handed to one coming into the course: from before, not happening now)
};

struct Event {
    uint8_t type = 0;
    uint8_t slot = 0;      // whose action (filled in by the server)
    uint16_t course = kNoCourse;
    uint32_t a = 0, b = 0, c = 0, d = 0, e = 0;
    uint32_t f = 0, g = 0, h = 0, i = 0, j = 0;   // more (kEvKill: how an enemy died, kDeathTag)
};
constexpr size_t kEventMost = 46;   // written (WriteEvent: only the numbers that are not 0)
// kEvKill's d: the actor was a boss (it comes back when its room empties: every defeat counts)
constexpr uint32_t kKillBoss = 0xB055;
constexpr uint32_t kKillRed = 0x4ED0;    // kEvKill's d: a red ring or red coin taken (passed on every time, not kept: it can be taken again)

// One player as the others see it. Pure presentation: nothing here moves anyone else's camera.
// On the world map (no course, stageFrames not 0: which map) it is their figure there: pos, rot, anim,
// speed[0] its size, animFrame the blend, autoPos the space it is at, kAutoOnGround standing on it, scroll
// the way it came (a direction: where a line behind it goes).
struct PlayerState {
    uint32_t seq = 0;          // sender's frame counter: newer replaces older
    uint16_t course = kNoCourse;
    uint8_t area = 0;
    uint8_t flags = 0;         // kPs*
    uint8_t character = 0;     // PLAYER_TYPE (0 Mario, 1 Luigi, 2 blue Toad, 3 yellow Toad)
    uint8_t powerup = 0;       // PLAYER_POWERUP
    uint8_t direction = 0;     // 0 right, 1 left
    uint8_t layer = 0;
    float pos[3] = {};
    float speed[2] = {};
    int16_t rot[3] = {};
    uint16_t anim = 0;         // the model's animation
    float animFrame = 0;
    float animRate = 1;
    uint16_t bodyAnim = 0xFFFF;  // the upper body's own animation (carrying: arms up), 0xFFFF none
    float bodyFrame = 0;
    uint32_t timer = 0;        // the course timer (dStageTimer_c +4, 1/4096 units); 0 = none (not in a course, cleared)
    // The player's last sound effects (dAudio::SndObjctPly_c::startSound): the newest kStateSounds, and how
    // many it has made in all (sounds = soundCount - i - 1 for sound i), so a state lost loses none.
    uint16_t soundCount = 0;
    uint16_t sound[4] = {};    // sound id (0: none)
    int16_t soundArg[4] = {};  // startSound(id, arg, ...)'s second argument (kSoundHasArg)
    uint8_t soundFlags = 0;    // bit i: sound i was made with an argument
    float scroll[2] = {};      // the point its camera follows (dAcPy_c +5420)
    // Its screen, as its game has it (kCamFields: dBgParameter_c's and dBgGm_c's).
    float cam[10] = {};
    // The course's auto-scroll as its game has it (dBg_c +0x90000...), for one who comes back in to go on from.
    uint8_t autoFlags = 0;     // kAuto*
    uint8_t zone = 0;          // the zone it is in (dScStage_c +0x120F)
    uint8_t autoSet[5] = {};   // the scroll sprite's settings (+192..+196: path, turns, loop to, at the end, axes)
    uint16_t autoRan = 0;      // frames it has run in this area (0: no auto-scroll here so far)
    int16_t autoNode = 0;      // the path's point it goes to (+236)
    int16_t autoLoops = 0;     // +240
    int16_t autoAngle[2] = {}; // +248, +250
    float autoPos[2] = {};     // +172, +176: the screen's left and top
    float autoSpeed = 0;       // +184
    uint32_t stageFrames = 0;  // the stage's frame count (what goes back and forth by the clock is placed by it)
    int32_t timerStep = 0;     // the two clocks, a frame: the timer goes down by this, the count up by stageStep
    uint8_t stageStep = 0;     // (so they are only sent when they do something else: see StateSender)
    uint32_t autoSeq = 0;      // not sent: the seq of the state the auto-scroll fields came with
};
enum AutoFlags : uint8_t {
    kAutoOn = 0x01,            // scrolling now (+198)
    kAutoOnGround = 0x02,      // the player stands on the ground
    kAutoBusy = 0x04,          // the player is in a demo (a pipe, growing, coming in)
    kAutoPlacing = 0x08,       // being put where another player is (or only just): not to be lifted
    // The upper four bits: a player's slot + 1 (0 none, or an older build). With kPsCarried, the one who holds
    // this player up; without, the one this player holds up. The other games keep the one on the other's head.
};
constexpr int kAutoHoldShift = 4;
constexpr int kStateSounds = 4;

enum PlayerStateFlags : uint8_t {
    kPsVisible = 0x01,   // drawn (not in a pipe / between areas / dead and gone)
    kPsDead = 0x02,
    kPsStar = 0x04,
    kPsGoal = 0x08,
    kPsCarried = 0x10,   // held over another player's head (in its own game)
    kPsDucksHeld = 0x40, // holds someone up under a low ceiling (in its own game): the one held ducks
    kPsLifting = 0x80,   // lifts or carries something (in its own game): not to be lifted itself
    kPsBubble = 0x20,    // (not used: was a player dead in a bubble; the bit stays kept)
};

struct SlotInfo {
    uint8_t connected = 0;
    uint8_t ready = 0;
    uint16_t course = kNoCourse;
    char name[kNameLen] = {};
};

struct RoomInfo {
    SlotInfo slots[kMaxPlayers];
    uint16_t proposedCourse = kNoCourse;
    uint8_t started = 0;   // a START went out and nobody left the course since
    uint8_t options = 0;   // kRoomOpt*: the server's settings, the same for everyone in the room
};
enum RoomOptions : uint8_t {
    kRoomOptBubbles = 0x01,   // (not used: was the bubble feature; the bit stays kept)
};

// ---- serialization ----
struct Writer {
    uint8_t data[kMaxPacket];
    size_t size = 0;
    bool overflow = false;
    void Raw(const void* p, size_t n) {
        if (size + n > sizeof(data)) { overflow = true; return; }
        std::memcpy(data + size, p, n);
        size += n;
    }
    void U8(uint8_t v) { Raw(&v, 1); }
    void U16(uint16_t v) { Raw(&v, 2); }
    void U32(uint32_t v) { Raw(&v, 4); }
    void F32(float v) { Raw(&v, 4); }
    void I16(int16_t v) { Raw(&v, 2); }
    void Header(Type t) { U32(kMagic); U8(kVersion); U8(t); }
};

struct Reader {
    const uint8_t* data;
    size_t size;
    size_t pos = 0;
    bool bad = false;
    Reader(const void* d, size_t n) : data(static_cast<const uint8_t*>(d)), size(n) {}
    void Raw(void* p, size_t n) {
        if (pos + n > size) { bad = true; std::memset(p, 0, n); return; }
        std::memcpy(p, data + pos, n);
        pos += n;
    }
    uint8_t U8() { uint8_t v; Raw(&v, 1); return v; }
    uint16_t U16() { uint16_t v; Raw(&v, 2); return v; }
    uint32_t U32() { uint32_t v; Raw(&v, 4); return v; }
    float F32() { float v; Raw(&v, 4); return v; }
    int16_t I16() { int16_t v; Raw(&v, 2); return v; }
    // Checks magic and version; returns the type, 0 when the packet is not ours.
    uint8_t Header() {
        if (U32() != kMagic) return 0;
        if (U8() != kVersion) return 0;
        uint8_t t = U8();
        return bad ? 0 : t;
    }
};

// (Only the numbers that are not 0: which, in a mask before them.)
inline void WriteEvent(Writer& w, const Event& e) {
    const uint32_t v[10] = {e.a, e.b, e.c, e.d, e.e, e.f, e.g, e.h, e.i, e.j};
    uint16_t mask = 0;
    for (int i = 0; i < 10; ++i) if (v[i] != 0) mask |= static_cast<uint16_t>(1u << i);
    w.U8(e.type); w.U8(e.slot); w.U16(e.course); w.U16(mask);
    for (uint32_t x : v) if (x != 0) w.U32(x);
}
inline Event ReadEvent(Reader& r) {
    Event e;
    e.type = r.U8(); e.slot = r.U8(); e.course = r.U16();
    const uint16_t mask = r.U16();
    uint32_t* const v[10] = {&e.a, &e.b, &e.c, &e.d, &e.e, &e.f, &e.g, &e.h, &e.i, &e.j};
    for (int i = 0; i < 10; ++i) if ((mask & (1u << i)) != 0) *v[i] = r.U32();
    return e;
}

// A thing in the course (enemy, platform, item) as the player simulating it has it. key: a course
// sprite's area << 48 | type << 32 | x << 16 | y, or a spawned item's 0xFE << 56 | slot << 32 | number.
struct EntityState {
    uint64_t key = 0;
    float pos[2] = {};
    float speed[2] = {};
    uint8_t direction = 0;
    uint8_t flags = 0;         // kEnt* (Yoshis: ridden)
    int16_t angleY = 0;        // which way the model faces (turns follow it)
    uint32_t state = 0;        // the enemy's state (sStateIDIf_c address: the same in every game), 0 none;
                               // Yoshis: their settings (colour)
    uint16_t anim = 0xFFFF;    // Yoshis: the model's animation, its speed (x 256) and frame
    int16_t animRate = 0;
    float animFrame = 0.0f;
    uint16_t gen = 0;          // course enemies: ownership generation. Whoever hits an enemy, or comes much
                               // nearer than its runner, takes it over with gen + 1; the highest gen (then the
                               // lowest slot) runs it, everyone else follows.
};
constexpr size_t kEntityMost = 42;   // written; 34 for one without an animation (WriteEntity)
enum EntityFlags : uint8_t {
    kEntRidden = 0x01,         // a Yoshi someone rides (in the sender's game: the rider's)
    kEntMouthFull = 0x02,      // a Yoshi with something in its mouth (cheeks out: dYoshiMdl_c +380 bit 8)
    kEntTongue = 0x04,         // a Yoshi with its tongue out (daYoshi_c's eat state StateID_Eat)
    kEntPlatform = 0x08,       // a moving platform: anim is its x angle, animRate its z angle, animFrame
                               // its age (frames since its sender's copy was made)
    kEntHeld = 0x10,           // held by the sender's player (a shell, an enemy frozen in its ice block): speed is
                               // then its place less that player's, to be kept on its stand-in
                               // (kEntRidden: the same, the Yoshi's place less its rider's)
    kEntGoX = 0x20,            // it really moves as its speed says, sideways / up and down: between two reports it
    kEntGoY = 0x40,            // goes on so (else it is kept where it was reported)
    kEntDone = 0x80,           // a Yoshi its sender runs no longer: anyone's to run
};
constexpr double kEntAhead = 12.0;   // frames it goes on so, at most: sender and followers count alike

// Yoshis and platforms use the animation fields; an enemy or item is sent without them.
inline bool EntityHasAnim(uint64_t key, uint8_t flags) { return (key >> 56) == 0xFD || (flags & kEntPlatform) != 0; }
inline void WriteEntity(Writer& w, const EntityState& s) {
    w.U32(static_cast<uint32_t>(s.key >> 32)); w.U32(static_cast<uint32_t>(s.key));
    w.F32(s.pos[0]); w.F32(s.pos[1]); w.F32(s.speed[0]); w.F32(s.speed[1]); w.U8(s.direction); w.U8(s.flags);
    w.I16(s.angleY); w.U32(s.state);
    if (EntityHasAnim(s.key, s.flags)) { w.U16(s.anim); w.I16(s.animRate); w.F32(s.animFrame); }
    w.U16(s.gen);
}
inline EntityState ReadEntity(Reader& r) {
    EntityState s;
    const uint64_t hi = r.U32();
    s.key = (hi << 32) | r.U32();
    s.pos[0] = r.F32(); s.pos[1] = r.F32(); s.speed[0] = r.F32(); s.speed[1] = r.F32();
    s.direction = r.U8(); s.flags = r.U8();
    s.angleY = r.I16(); s.state = r.U32();
    if (EntityHasAnim(s.key, s.flags)) { s.anim = r.U16(); s.animRate = r.I16(); s.animFrame = r.F32(); }
    s.gen = r.U16();
    return s;
}

// A player's state goes in parts: its core (where it is, how it looks) every time, the others when they are news
// (StateSender says when), and all of them twice a second, for what was lost on the way.
enum StatePart : uint8_t {
    kPartClock = 0x01,    // timer, stageFrames, and their steps
    kPartSounds = 0x02,
    kPartCamera = 0x04,   // scroll, cam
    kPartAuto = 0x08,     // zone, the auto-scroll (on the world map: the space its figure is at)
    kPartAll = 0x0F,
};
inline void WriteState(Writer& w, const PlayerState& s, uint8_t parts = kPartAll) {
    w.U32(s.seq); w.U16(s.course);
    w.U8(s.area); w.U8(s.flags); w.U8(s.character); w.U8(s.powerup); w.U8(s.direction); w.U8(s.layer); w.U8(s.autoFlags);
    for (float v : s.pos) w.F32(v);
    for (float v : s.speed) w.F32(v);
    for (int16_t v : s.rot) w.I16(v);
    w.U16(s.anim); w.F32(s.animFrame); w.F32(s.animRate); w.U16(s.bodyAnim); w.F32(s.bodyFrame);
    w.U8(parts);
    if ((parts & kPartClock) != 0) {
        w.U32(s.timer); w.U32(static_cast<uint32_t>(s.timerStep)); w.U32(s.stageFrames); w.U8(s.stageStep);
    }
    if ((parts & kPartSounds) != 0) {
        w.U16(s.soundCount);
        for (int i = 0; i < kStateSounds; ++i) w.U16(s.sound[i]);
        for (int i = 0; i < kStateSounds; ++i) w.I16(s.soundArg[i]);
        w.U8(s.soundFlags);
    }
    if ((parts & kPartCamera) != 0) {
        w.F32(s.scroll[0]); w.F32(s.scroll[1]);
        for (float v : s.cam) w.F32(v);
    }
    if ((parts & kPartAuto) != 0) {
        w.U8(s.zone);
        for (uint8_t v : s.autoSet) w.U8(v);
        w.U16(s.autoRan); w.I16(s.autoNode); w.I16(s.autoLoops); w.I16(s.autoAngle[0]); w.I16(s.autoAngle[1]);
        w.F32(s.autoPos[0]); w.F32(s.autoPos[1]); w.F32(s.autoSpeed);
    }
}
// Reads over `s`: what did not come is left as it was. Returns the parts that came.
inline uint8_t ReadState(Reader& r, PlayerState& s) {
    s.seq = r.U32(); s.course = r.U16();
    s.area = r.U8(); s.flags = r.U8(); s.character = r.U8(); s.powerup = r.U8(); s.direction = r.U8(); s.layer = r.U8();
    s.autoFlags = r.U8();
    for (float& v : s.pos) v = r.F32();
    for (float& v : s.speed) v = r.F32();
    for (int16_t& v : s.rot) v = r.I16();
    s.anim = r.U16(); s.animFrame = r.F32(); s.animRate = r.F32(); s.bodyAnim = r.U16(); s.bodyFrame = r.F32();
    const uint8_t parts = r.U8();
    if ((parts & kPartClock) != 0) {
        s.timer = r.U32(); s.timerStep = static_cast<int32_t>(r.U32()); s.stageFrames = r.U32(); s.stageStep = r.U8();
    }
    if ((parts & kPartSounds) != 0) {
        s.soundCount = r.U16();
        for (int i = 0; i < kStateSounds; ++i) s.sound[i] = r.U16();
        for (int i = 0; i < kStateSounds; ++i) s.soundArg[i] = r.I16();
        s.soundFlags = r.U8();
    }
    if ((parts & kPartCamera) != 0) {
        s.scroll[0] = r.F32(); s.scroll[1] = r.F32();
        for (float& v : s.cam) v = r.F32();
    }
    if ((parts & kPartAuto) != 0) {
        s.zone = r.U8();
        for (uint8_t& v : s.autoSet) v = r.U8();
        s.autoRan = r.U16(); s.autoNode = r.I16(); s.autoLoops = r.I16(); s.autoAngle[0] = r.I16(); s.autoAngle[1] = r.I16();
        s.autoPos[0] = r.F32(); s.autoPos[1] = r.F32(); s.autoSpeed = r.F32();
        s.autoSeq = s.seq;
    }
    return parts;
}

// The two clocks as they are some frames after they were last sent: both ends work it out alike.
struct StateClock {
    uint32_t seq = 0, timer = 0, frames = 0;
    int32_t step = 0;
    uint8_t up = 0;
    void Set(const PlayerState& s) { seq = s.seq; timer = s.timer; step = s.timerStep; frames = s.stageFrames; up = s.stageStep; }
    void At(PlayerState& s) const {
        const uint32_t n = s.seq - seq;
        s.timerStep = step;
        s.stageStep = up;
        s.stageFrames = frames + n * up;
        const int64_t t = static_cast<int64_t>(timer) - static_cast<int64_t>(n) * step;
        s.timer = timer == 0 ? 0 : t > 1 ? static_cast<uint32_t>(t) : 1;
    }
};

// The receiving end (the server, and every client for each of the others): the whole state, put together.
struct StateMerge {
    PlayerState state;
    uint8_t have = 0;     // the parts that ever came: not to be shown before it is all there
    bool any = false;
    StateClock clock;
    // False: broken, or older than what is here (late, repeated).
    bool Take(Reader& r) {
        PlayerState s = state;
        const uint8_t parts = ReadState(r, s);
        if (r.bad) return false;
        if (any && s.seq <= state.seq) {
            if (state.seq - s.seq < 600) return false;
            have = 0;   // that player's game restarted: start over
        }
        if ((parts & kPartClock) != 0) clock.Set(s); else clock.At(s);
        state = s;
        have |= parts;
        any = true;
        return true;
    }
    bool Whole() const { return have == kPartAll; }
};

// The sending end: whether this frame's state is worth a packet, and which parts of it.
struct StateSender {
    PlayerState sent;           // as the others have it
    bool any = false;
    uint32_t fullSeq = 0, camSeq = 0, autoSeq = 0;
    uint8_t again[4] = {};      // a part that changed goes in the next packets too, in case one is lost
    StateClock clock;

    static bool Same(const float* a, const float* b, int n, float by) {
        for (int i = 0; i < n; ++i) if (!(a[i] - b[i] <= by && b[i] - a[i] <= by)) return false;
        return true;
    }
    bool PlaceChanged(const PlayerState& s) const { return s.course != sent.course || s.area != sent.area; }
    // alone: nobody else in the room. (The connection repeats the last state every 250 ms whatever this says.)
    bool Due(const PlayerState& s, bool alone) const {
        if (!any || PlaceChanged(s) || s.seq < sent.seq) return true;
        const uint32_t since = s.seq - sent.seq;
        if (since == 0) return false;
        if (alone) return since >= 30;
        if (s.flags != sent.flags || s.character != sent.character || s.powerup != sent.powerup || s.direction != sent.direction ||
            s.layer != sent.layer || s.autoFlags != sent.autoFlags || s.anim != sent.anim || s.bodyAnim != sent.bodyAnim ||
            s.soundCount != sent.soundCount || !Same(s.pos, sent.pos, 3, 0.01f) || !Same(s.speed, sent.speed, 2, 0.01f) ||
            std::memcmp(s.rot, sent.rot, sizeof(s.rot)) != 0) return true;
        // Standing: 20 times a second, as the others show it 70 ms late, so there is always one ahead of what
        // they show and its animation runs smoothly. Nothing moving at all: 15 times.
        const bool animated = s.animFrame != sent.animFrame || s.bodyFrame != sent.bodyFrame || s.animRate != sent.animRate ||
                              !Same(s.cam, sent.cam, 10, 0.01f);
        return since >= (animated ? 3u : 4u);
    }
    // Writes it, as sent now. wholeCamera: the camera every frame (not asked for now).
    void Write(Writer& w, const PlayerState& s, bool wholeCamera) {
        uint8_t parts = 0;
        if (!any || PlaceChanged(s) || s.seq < sent.seq) {
            parts = kPartAll;
            for (uint8_t& n : again) n = 2;
        } else {
            for (int i = 0; i < 4; ++i) if (again[i] > 0) { parts |= static_cast<uint8_t>(1u << i); --again[i]; }
            if (s.seq - fullSeq >= 30) parts = kPartAll;
            PlayerState as = s;
            clock.At(as);
            const int64_t off = static_cast<int64_t>(as.timer) - static_cast<int64_t>(s.timer);
            if ((as.timer == 0) != (s.timer == 0) || off > 0x100 || off < -0x100 || as.stageFrames != s.stageFrames) News(parts, 0, 2);
            if (s.soundCount != sent.soundCount) News(parts, 1, 3);
            const bool view = !Same(s.cam, sent.cam, 10, 0.01f) || !Same(s.scroll, sent.scroll, 2, 0.01f);
            if (view && (wholeCamera || s.seq - camSeq >= 6 || s.course == kNoCourse || !Same(s.cam, sent.cam, 10, 16.0f))) {
                parts |= kPartCamera;
            }
            if (s.zone != sent.zone || std::memcmp(s.autoSet, sent.autoSet, sizeof(s.autoSet)) != 0 || s.autoNode != sent.autoNode ||
                s.autoLoops != sent.autoLoops || (s.course == kNoCourse && !Same(s.autoPos, sent.autoPos, 2, 0.01f))) {
                News(parts, 3, 2);
            } else if (s.seq - autoSeq >= 6 && (s.autoRan != sent.autoRan || !Same(s.autoPos, sent.autoPos, 2, 0.01f) ||
                                                s.autoSpeed != sent.autoSpeed)) {
                parts |= kPartAuto;
            }
        }
        WriteState(w, s, parts);
        // What the others have now: the parts not sent stay as they were.
        PlayerState now = s;
        if ((parts & kPartCamera) == 0) {
            std::memcpy(now.cam, sent.cam, sizeof(now.cam));
            std::memcpy(now.scroll, sent.scroll, sizeof(now.scroll));
        } else camSeq = s.seq;
        if ((parts & kPartAuto) == 0) {
            now.zone = sent.zone;
            std::memcpy(now.autoSet, sent.autoSet, sizeof(now.autoSet));
            now.autoRan = sent.autoRan; now.autoNode = sent.autoNode; now.autoLoops = sent.autoLoops;
            std::memcpy(now.autoAngle, sent.autoAngle, sizeof(now.autoAngle));
            std::memcpy(now.autoPos, sent.autoPos, sizeof(now.autoPos));
            now.autoSpeed = sent.autoSpeed;
        } else autoSeq = s.seq;
        if ((parts & kPartClock) != 0) clock.Set(s);
        if (parts == kPartAll) fullSeq = s.seq;
        sent = now;
        any = true;
    }
private:
    void News(uint8_t& parts, int part, uint8_t times) {
        parts |= static_cast<uint8_t>(1u << part);
        again[part] = times;
    }
};

inline void WriteRoom(Writer& w, const RoomInfo& room) {
    for (const SlotInfo& s : room.slots) {
        w.U8(s.connected); w.U8(s.ready); w.U16(s.course); w.Raw(s.name, kNameLen);
    }
    w.U16(room.proposedCourse); w.U8(room.started); w.U8(room.options);
}
inline RoomInfo ReadRoom(Reader& r) {
    RoomInfo room;
    for (SlotInfo& s : room.slots) {
        s.connected = r.U8(); s.ready = r.U8(); s.course = r.U16(); r.Raw(s.name, kNameLen);
        s.name[kNameLen - 1] = 0;
    }
    room.proposedCourse = r.U16(); room.started = r.U8(); room.options = r.U8();
    return room;
}

// Reliable, in-order event channel (one per direction per connection). Owner sends Pending()
// events, receiver acknowledges the highest in-order sequence it applied.
struct ReliableOut {
    static constexpr int kCap = 4096;
    Event events[kCap];
    uint32_t firstSeq = 1;   // sequence of events[head]
    int head = 0, count = 0;
    uint32_t sentTo = 1;     // sequence after the newest event ever written into a packet
    bool Push(const Event& e) {
        if (count == kCap) return false;   // peer far behind: the connection will time out
        events[(head + count) % kCap] = e;
        ++count;
        return true;
    }
    void Ack(uint32_t ack) {
        while (count > 0 && firstSeq <= ack) { head = (head + 1) % kCap; --count; ++firstSeq; }
    }
    // Writes the unacknowledged events, oldest first, as many as fit: seq of the first, then count.
    void Write(Writer& w, uint32_t ownAck) {
        w.U32(ownAck); w.U32(firstSeq);
        const size_t at = w.size;
        w.U8(0);
        int n = 0;
        while (n < count && n < 200 && w.size + kEventMost <= kMaxPacket) { WriteEvent(w, events[(head + n) % kCap]); ++n; }
        w.data[at] = static_cast<uint8_t>(n);
        if (firstSeq + static_cast<uint32_t>(n) > sentTo) sentTo = firstSeq + static_cast<uint32_t>(n);
    }
    // Events never sent so far (more were waiting than one packet holds): to go out now, not at the resend.
    bool Unsent() const { return count > 0 && firstSeq + static_cast<uint32_t>(count) > sentTo; }
};

struct ReliableIn {
    uint32_t applied = 0;    // highest sequence handed on
    // Events in the last packet read (new or repeated). Only a packet with some is answered: answering bare
    // acknowledgements too, both ends answered each other's for ever, as fast as the line went.
    int lastCount = 0;
    // Reads a kEvents / kPeerEvents body; calls fn(event) for each new in-order event. Returns the
    // peer's acknowledgement of our own channel.
    template <typename Fn>
    uint32_t Read(Reader& r, Fn&& fn) {
        uint32_t peerAck = r.U32();
        uint32_t seq = r.U32();
        uint8_t n = r.U8();
        lastCount = r.bad ? 0 : n;
        for (int i = 0; i < n && !r.bad; ++i, ++seq) {
            Event e = ReadEvent(r);
            if (r.bad) break;
            if (seq == applied + 1) { applied = seq; fn(e); }
        }
        return peerAck;
    }
};

} // namespace OnlineProto
