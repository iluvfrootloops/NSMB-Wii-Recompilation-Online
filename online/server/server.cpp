// Dedicated server for NSMBW / Newer online play. Holds rooms of up to four players; no player hosts.
//
//   nsmbw-server [--port 52140]
//
// One thread, one UDP socket. Each client is tracked on its own: its own timeout, its own reliable
// event queues, and nothing the server does ever waits on a client. A client that stops sending is
// dropped after OnlineProto::kTimeoutMs and the rest of its room plays on. Malformed packets are
// dropped (every read is bounds-checked).
#include "netplay/net_socket.h"
#include "online/online_protocol.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <string>
#include <vector>

using namespace OnlineProto;
using Netplay::Address;
using Clock = std::chrono::steady_clock;

namespace {

uint64_t NowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
}

struct Room;

struct Client {
    Address addr;
    Room* room = nullptr;
    int slot = 0;
    char name[kNameLen] = {};
    uint64_t lastHeard = 0;
    uint64_t lastResend = 0;
    bool eventsDirty = false;    // events queued since the last send: they go out at the next pace step
    bool ready = false;
    uint16_t course = kNoCourse;
    ReliableOut out;
    ReliableIn in;
    StateMerge state;                    // this player's, whole
    bool follows[kMaxPlayers] = {};      // whose changes this client is sent as they come (it had a whole state of theirs)
    uint64_t farAt[kMaxPlayers] = {};    // when it was last sent a whole one, of a player in another course
};
// Players in another course (or on the map while this one plays): their whole state, this often.
constexpr uint64_t kFarMs = 200;

// What happened in one course, as the players who were there left it.
constexpr uint64_t kCourseResetMs = 2000;

constexpr size_t kMaxItems = 64;
struct CourseWorld {
    std::vector<Event> log;               // kills and midway points, in the order the server accepted them
    std::set<std::tuple<uint8_t, uint32_t, uint32_t>> once;   // kill / midway (type, a, b) already accepted
    std::map<uint64_t, uint32_t> tiles;   // tile key -> its current tile
    std::map<uint32_t, uint32_t> flags;   // flag -> on/off
    std::vector<Event> items;             // items that came out and nobody has taken yet (the last kMaxItems)
    uint64_t emptySince = 0;              // when the last player left (0 = someone is in it)
};

struct Room {
    std::string name;
    Client* slots[kMaxPlayers] = {};
    std::map<uint16_t, CourseWorld> worlds;
    uint16_t proposed = kNoCourse;
    bool started = false;
};

Netplay::UdpSocket g_socket;
std::map<std::string, std::unique_ptr<Room>> g_rooms;
std::vector<std::unique_ptr<Client>> g_clients;

void Send(const Address& to, const Writer& w) {
    if (!w.overflow) g_socket.SendTo(to, w.data, w.size);
}

Client* FindClient(const Address& a) {
    for (auto& c : g_clients) if (c->addr == a) return c.get();
    return nullptr;
}

uint8_t g_options = 0;   // kRoomOpt* (none in use)

RoomInfo MakeRoomInfo(const Room& room) {
    RoomInfo info;
    for (int i = 0; i < kMaxPlayers; ++i) {
        const Client* c = room.slots[i];
        if (!c) continue;
        info.slots[i].connected = 1;
        info.slots[i].ready = c->ready ? 1 : 0;
        info.slots[i].course = c->course;
        std::memcpy(info.slots[i].name, c->name, kNameLen);
    }
    info.proposedCourse = room.proposed;
    info.started = room.started ? 1 : 0;
    info.options = g_options;
    return info;
}

void BroadcastRoom(const Room& room) {
    Writer w;
    w.Header(kRoom);
    WriteRoom(w, MakeRoomInfo(room));
    for (Client* c : room.slots) if (c) Send(c->addr, w);
}

void FlushEvents(Client& c) {
    c.eventsDirty = false;
    if (c.out.count == 0) return;
    Writer w;
    w.Header(kPeerEvents);
    c.out.Write(w, c.in.applied);
    Send(c.addr, w);
    c.lastResend = NowMs();
}

// Acknowledge the client's events even when we have none of our own to send.
void SendAck(Client& c) {
    c.eventsDirty = false;   // (it carries the waiting events too)
    Writer w;
    w.Header(kPeerEvents);
    c.out.Write(w, c.in.applied);
    Send(c.addr, w);
    c.lastResend = NowMs();
}

void Queue(Client& c, const Event& e) {
    if (!c.out.Push(e)) {
        std::printf("[%s] %s: event queue full\n", c.room->name.c_str(), c.name);
    }
    c.eventsDirty = true;
}

// Events go out paced, not one packet each the moment they come: with 8 players a burst (a row of kills,
// a course's history for one coming in) would otherwise be a packet per event to each of them, every one
// carrying the whole unacknowledged window again. Each client gets at most one events packet per pace
// step, holding everything queued since; what is left after an acknowledgement goes in the next step.
constexpr uint64_t kPaceMs = 15;
void PaceEvents(uint64_t now) {
    for (auto& c : g_clients) {
        if (c->out.count == 0) { c->eventsDirty = false; continue; }
        const bool due = c->eventsDirty ? now - c->lastResend >= kPaceMs : now - c->lastResend >= kResendMs;
        if (due) FlushEvents(*c);
    }
}

void RemoveClient(Client* c, const char* why) {
    Room* room = c->room;
    std::printf("[%s] slot %d (%s) left: %s\n", room->name.c_str(), c->slot + 1, c->name, why);
    room->slots[c->slot] = nullptr;
    for (size_t i = 0; i < g_clients.size(); ++i) {
        if (g_clients[i].get() == c) { g_clients.erase(g_clients.begin() + static_cast<long>(i)); break; }
    }
    bool empty = true;
    for (Client* s : room->slots) if (s) empty = false;
    if (empty) {
        std::printf("[%s] empty, closed\n", room->name.c_str());
        g_rooms.erase(room->name);
        return;
    }
    BroadcastRoom(*room);
}

// The client entered `course`: hand it everything that already happened there.
void EnterCourse(Client& c, uint16_t course) {
    c.course = course;
    if (course == kNoCourse) return;
    CourseWorld& world = c.room->worlds[course];
    world.emptySince = 0;
    const auto before = [&](Event e) { e.j = 1; Queue(c, e); };
    for (const Event& e : world.log) { if (e.type == kEvBlockUsed) before(e); else Queue(c, e); }
    for (const Event& e : world.items) before(e);
    // Tiles and flags as they stand now (not every change on the way).
    for (const auto& [key, tile] : world.tiles) {
        Event e;
        e.type = kEvTile;
        e.course = course;
        e.a = static_cast<uint32_t>(key >> 32);
        e.b = static_cast<uint32_t>(key);
        e.c = tile;
        Queue(c, e);
    }
    for (const auto& [flag, on] : world.flags) {
        Event e;
        e.type = kEvFlag;
        e.course = course;
        e.a = flag;
        e.b = on;
        Queue(c, e);
    }
}

void Distribute(Room& room, const Client* from, const Event& e) {
    for (Client* other : room.slots) {
        if (other && other != from && other->course == e.course) Queue(*other, e);
    }
}

void OnEvent(Client& c, Event e) {
    Room& room = *c.room;
    e.slot = static_cast<uint8_t>(c.slot);
    switch (e.type) {
    case kEvKill:
    case kEvMidway:
    case kEvBlockUsed:
    case kEvStarCoin: {
        if (e.course == kNoCourse) return;
        // A red ring or red coin: to everyone there now, every time (the ring comes back when its time runs out).
        if (e.type == kEvKill && e.d == kKillRed) { Distribute(room, &c, e); break; }
        CourseWorld& world = room.worlds[e.course];
        // (A boss comes back once its room is empty: each defeat goes on to who is there.)
        const bool again = e.type == kEvKill && e.d == kKillBoss;
        if (!world.once.insert({e.type, e.a, e.b}).second && !again) return;   // someone got there first
        world.log.push_back(e);
        if (e.type == kEvKill && (e.a >> 24) == 0xFE) {   // an item taken: gone for late comers too
            std::erase_if(world.items, [&](const Event& i) { return i.slot == (e.a & 0xFF) && (i.a & 0xFFFFFF) == e.b; });
        }
        Distribute(room, &c, e);
        break;
    }
    case kEvTile: {
        if (e.course == kNoCourse) return;
        CourseWorld& world = room.worlds[e.course];
        uint64_t key = (static_cast<uint64_t>(e.a) << 32) | e.b;
        auto it = world.tiles.find(key);
        if (it != world.tiles.end() && it->second == e.c) return;
        world.tiles[key] = e.c;
        Distribute(room, &c, e);
        break;
    }
    case kEvFlag: {
        if (e.course == kNoCourse) return;
        CourseWorld& world = room.worlds[e.course];
        auto it = world.flags.find(e.a);
        if (it != world.flags.end() && it->second == e.b) return;
        world.flags[e.a] = e.b;
        Distribute(room, &c, e);
        break;
    }
    case kEvSpawn:
        if (e.course == kNoCourse) return;
        {
            std::vector<Event>& items = room.worlds[e.course].items;
            if (items.size() >= kMaxItems) items.erase(items.begin());
            items.push_back(e);
        }
        Distribute(room, &c, e);
        break;
    case kEvShot:
        if (e.course == kNoCourse) return;
        Distribute(room, &c, e);   // live only
        break;
    case kEvPlayerAct:
    case kEvPlayerHit:
        if (e.a < kMaxPlayers && room.slots[e.a] && room.slots[e.a] != &c && room.slots[e.a]->course == e.course) {
            Queue(*room.slots[e.a], e);
        }
        break;
    case kEvClear:
        std::printf("[%s] %s cleared course %d-%d\n", room.name.c_str(), c.name, (e.course >> 8) + 1, (e.course & 0xFF) + 1);
        for (Client* other : room.slots) if (other && other != &c) Queue(*other, e);
        break;
    default:
        break;   // clients do not send START
    }
}

void MaybeStart(Room& room) {
    if (room.proposed == kNoCourse) return;
    int players = 0;
    for (Client* c : room.slots) {
        if (!c) continue;
        if (!c->ready) return;
        ++players;
    }
    if (players == 0) return;
    // A fresh start: the course's world is forgotten.
    room.worlds.erase(room.proposed);
    Event e;
    e.type = kEvStart;
    e.course = room.proposed;
    std::printf("[%s] starting course %d-%d with %d player(s)\n", room.name.c_str(), (e.course >> 8) + 1,
                (e.course & 0xFF) + 1, players);
    for (Client* c : room.slots) {
        if (!c) continue;
        c->ready = false;
        Queue(*c, e);
    }
    room.started = true;
    BroadcastRoom(room);
}

void OnHello(const Address& from, Reader& r) {
    char roomName[kRoomLen + 1] = {}, name[kNameLen] = {};
    r.Raw(roomName, kRoomLen);
    r.Raw(name, kNameLen);
    if (r.bad) return;
    name[kNameLen - 1] = 0;
    if (Client* existing = FindClient(from)) {   // a repeated hello: the welcome was lost
        Writer w;
        w.Header(kWelcome);
        w.U8(static_cast<uint8_t>(existing->slot));
        Send(from, w);
        BroadcastRoom(*existing->room);
        return;
    }
    std::string key(roomName);
    if (key.empty()) key = "default";
    auto& room = g_rooms[key];
    if (!room) { room = std::make_unique<Room>(); room->name = key; std::printf("[%s] room opened\n", key.c_str()); }
    int slot = -1;
    for (int i = 0; i < kMaxPlayers; ++i) if (!room->slots[i]) { slot = i; break; }
    if (slot < 0) {
        Writer w;
        w.Header(kReject);
        w.U8(kRoomFull);
        Send(from, w);
        return;
    }
    auto client = std::make_unique<Client>();
    client->addr = from;
    client->room = room.get();
    client->slot = slot;
    std::memcpy(client->name, name, kNameLen);
    if (!client->name[0]) std::snprintf(client->name, kNameLen, "Player %d", slot + 1);
    client->lastHeard = NowMs();
    for (Client* other : room->slots) if (other) { other->follows[slot] = false; other->farAt[slot] = 0; }   // (a new player in it)
    room->slots[slot] = client.get();
    std::printf("[%s] slot %d: %s joined from %s\n", key.c_str(), slot + 1, client->name, Netplay::ToString(from).c_str());
    g_clients.push_back(std::move(client));
    Writer w;
    w.Header(kWelcome);
    w.U8(static_cast<uint8_t>(slot));
    Send(from, w);
    BroadcastRoom(*room);
}

void OnPacket(const Address& from, const uint8_t* data, size_t size) {
    Reader r(data, size);
    const uint8_t type = r.Header();
    if (type == 0) return;
    if (type == kHello) { OnHello(from, r); return; }
    Client* c = FindClient(from);
    if (!c) {
        // Not in a room (dropped after a timeout, or the server restarted): ask it to say hello again.
        Writer w;
        w.Header(kReject);
        w.U8(0);
        Send(from, w);
        return;
    }
    c->lastHeard = NowMs();
    Room& room = *c->room;
    switch (type) {
    case kReady: {
        const bool ready = r.U8() != 0;
        const uint16_t proposal = r.U16();
        if (r.bad) return;
        if (ready && room.started && room.proposed != kNoCourse && c->course != room.proposed) {
            // The room is already playing: straight into its course.
            Event e;
            e.type = kEvStart;
            e.course = room.proposed;
            e.slot = static_cast<uint8_t>(c->slot);
            c->ready = false;
            Queue(*c, e);
            BroadcastRoom(room);
            break;
        }
        c->ready = ready;
        if (proposal != kNoCourse && !room.started) room.proposed = proposal;
        BroadcastRoom(room);
        MaybeStart(room);
        break;
    }
    case kState: {
        const uint8_t* const body = r.data + r.pos;
        const size_t bodySize = r.size - r.pos;
        if (!c->state.Take(r)) return;   // broken, or nothing new
        const PlayerState& s = c->state.state;
        if (s.course != c->course) {
            uint16_t old = c->course;
            EnterCourse(*c, s.course);
            if (old != kNoCourse) {
                bool anyone = false;
                for (Client* o : room.slots) if (o && o->course == old) anyone = true;
                if (!anyone) room.worlds[old].emptySince = NowMs();
            }
            // On its way in as the last one there left (that ended the room's game): it goes on, and the others can
            // follow.
            if (s.course != kNoCourse && s.course == room.proposed && !room.started) {
                room.started = true;
                for (Client* o : room.slots) if (o) o->ready = false;
                std::printf("[%s] course %d-%d goes on with slot %d\n", room.name.c_str(), (s.course >> 8) + 1, (s.course & 0xFF) + 1, c->slot + 1);
            }
            BroadcastRoom(room);
        }
        Writer w;
        w.Header(kPeerState);
        w.U8(static_cast<uint8_t>(c->slot));
        w.U32(0);
        Writer whole = w;
        w.Raw(body, bodySize);          // as it came: what changed
        WriteState(whole, s);
        const uint64_t now = NowMs();
        for (Client* o : room.slots) {
            if (!o || o == c) continue;
            bool& follows = o->follows[c->slot];
            if (o->course == c->course) {
                if (!follows && !c->state.Whole()) continue;
                Send(o->addr, follows ? w : whole);
                follows = true;
            } else {
                follows = false;
                if (!c->state.Whole() || now - o->farAt[c->slot] < kFarMs) continue;
                o->farAt[c->slot] = now;
                Send(o->addr, whole);
            }
        }
        break;
    }
    case kEntities: {
        // The enemies / platforms / items this player simulates: to the others in that course.
        const uint16_t course = r.U16();
        if (r.bad || course == kNoCourse || course != c->course) return;
        Writer w;
        w.Header(kPeerEntities);
        w.U8(static_cast<uint8_t>(c->slot));
        w.U16(course);
        w.Raw(r.data + r.pos, r.size - r.pos);
        if (w.overflow) return;
        for (Client* o : room.slots) if (o && o != c && o->course == course) Send(o->addr, w);
        break;
    }
    case kEvents: {
        uint32_t ack = c->in.Read(r, [&](const Event& e) { OnEvent(*c, e); });
        if (r.bad) return;
        c->out.Ack(ack);
        if (c->in.lastCount > 0) SendAck(*c);   // (never a bare acknowledgement: that would go on for ever)
        // More waiting than one packet holds (a long course history): the rest at the next pace step.
        if (c->out.Unsent()) c->eventsDirty = true;
        break;
    }
    case kBye:
        RemoveClient(c, "said goodbye");
        break;
    default:
        break;
    }
}

void Tick() {
    const uint64_t now = NowMs();
    // Timeouts: each client on its own.
    for (size_t i = 0; i < g_clients.size();) {
        Client* c = g_clients[i].get();
        if (now - c->lastHeard > kTimeoutMs) {
            char why[48];
            std::snprintf(why, sizeof(why), "nothing heard for %llu ms", static_cast<unsigned long long>(now - c->lastHeard));
            RemoveClient(c, why);
            continue;
        }
        ++i;
    }
    // A course everyone has left starts over the next time (as the game itself would): its kills,
    // blocks, item boxes, switches, red coins and so on are forgotten. A short wait covers a player
    // only passing through between screens.
    for (auto& [name, room] : g_rooms) {
        for (auto it = room->worlds.begin(); it != room->worlds.end();) {
            bool occupied = false;
            for (Client* c : room->slots) if (c && c->course == it->first) occupied = true;
            if (occupied) { it->second.emptySince = 0; ++it; continue; }
            if (it->second.emptySince == 0) it->second.emptySince = now;
            if (now - it->second.emptySince > kCourseResetMs) {
                std::printf("[%s] everyone left course %d-%d: it starts over\n", room->name.c_str(), (it->first >> 8) + 1,
                            (it->first & 0xFF) + 1);
                if (it->first == room->proposed) room->started = false;
                it = room->worlds.erase(it);
                continue;
            }
            ++it;
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    uint16_t port = kDefaultPort;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) port = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--bubbles") == 0 && i + 1 < argc) ++i;   // (an option of older builds: taken and ignored)
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (!g_socket.Open(port)) {
        std::printf("cannot open UDP port %u\n", port);
        return 1;
    }
    std::printf("NSMBW online server on UDP port %u (protocol %u, %d players a room)\n", port, kVersion, kMaxPlayers);
    uint8_t buffer[2048];
    uint64_t lastTick = 0, lastRoom = 0;
    for (;;) {
        Address from;
        const int n = g_socket.ReceiveFrom(from, buffer, sizeof(buffer), 5);
        if (n > 0) OnPacket(from, buffer, static_cast<size_t>(n));
        const uint64_t now = NowMs();
        PaceEvents(now);
        if (now - lastTick >= 20) { Tick(); lastTick = now; }
        if (now - lastRoom >= 1000) {
            for (auto& [name, room] : g_rooms) BroadcastRoom(*room);
            lastRoom = now;
        }
    }
}
