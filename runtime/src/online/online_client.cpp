#include <algorithm>
#include "online/online_client.h"

#include "netplay/net_socket.h"
#include "runtime_log.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace OnlineClient {
namespace {

using namespace OnlineProto;
using Clock = std::chrono::steady_clock;
constexpr double kFrameMs = 1000.0 / 60.0;
constexpr double kForgetEntityMs = 2500.0;   // an entity not reported for this long is dropped
constexpr const char* kRoomFullText = "room is full";
constexpr double kLostMs = 3000.0;   // nothing from the server this long: reconnecting

struct State {
    Config config;
    std::mutex mutex;
    std::thread thread;
    std::atomic<bool> stop{false};
    Netplay::UdpSocket socket;
    Netplay::Address server;
    bool resolved = false;
    bool resolveFailed = false;   // the last look-up of the server's name found nothing

    // connection
    bool welcomed = false;
    bool everConnected = false;
    int slot = -1;
    double lastHeard = 0;
    double lastHello = -1e9;
    std::string status = "connecting";
    RoomInfo room;

    // reliable channels (reset with every new slot: the server's side starts over too)
    ReliableOut out;
    ReliableIn in;
    double lastEventSend = -1e9;
    bool eventsDirty = false;
    std::deque<Event> incoming;

    // local player
    PlayerState local;
    bool localDirty = false;
    double lastStateSend = -1e9;
    bool ready = false;
    uint16_t proposal = kNoCourse;
    bool readyDirty = false;
    double lastReadySend = -1e9;

    PeerView peers[kMaxPlayers];
    StateMerge peerStates[kMaxPlayers];
    StateSender sender;
    OnlinePlayback::ArrivalClock arrivals[kMaxPlayers];
    // What goes over the line, for the log (every 30 s).
    struct Traffic { uint64_t out = 0, in = 0, state = 0, entities = 0, events = 0; uint32_t packets = 0; double since = 0; } traffic;

    // entities: ours to send, the others' as they arrive
    std::vector<EntityState> entitiesOut;
    uint16_t entitiesCourse = kNoCourse;
    uint8_t entitiesArea = 0;
    bool entitiesDirty = false;
    std::unordered_map<uint64_t, RemoteEntity> entitiesIn;
    // testing (lag=ms): packets held back half the ping each way
    struct Delayed { double due; std::vector<uint8_t> bytes; };
    std::deque<Delayed> lagOut, lagIn;
};

std::atomic<State*> g_state{nullptr};
std::atomic<bool> g_active{false};
const Clock::time_point g_epoch = Clock::now();

std::string Field(const std::string& text, const char* key) {
    const std::string needle = std::string(key) + "=";
    size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos) {
        if (pos == 0 || text[pos - 1] == ';') {
            const size_t start = pos + needle.size();
            const size_t end = text.find(';', start);
            return text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        }
        pos += needle.size();
    }
    return {};
}

void SendRaw(State& s, const Writer& w) {
    if (w.overflow || !s.resolved) return;
    s.traffic.out += w.size;
    ++s.traffic.packets;
    const uint8_t type = w.size > 5 ? w.data[5] : 0;
    (type == kState ? s.traffic.state : type == kEntities ? s.traffic.entities : s.traffic.events) += w.size;
    if (s.config.lagMs > 0.0) {
        s.lagOut.push_back({NowMs() + s.config.lagMs * 0.5, std::vector<uint8_t>(w.data, w.data + w.size)});
        return;
    }
    s.socket.SendTo(s.server, w.data, w.size);
}

void SendHello(State& s, double now) {
    Writer w;
    w.Header(kHello);
    char room[kRoomLen] = {}, name[kNameLen] = {};
    std::strncpy(room, s.config.room.c_str(), kRoomLen - 1);
    std::strncpy(name, s.config.name.c_str(), kNameLen - 1);
    w.Raw(room, kRoomLen);
    w.Raw(name, kNameLen);
    SendRaw(s, w);
    s.lastHello = now;
}

void ResetChannels(State& s) {
    s.out = ReliableOut();
    s.in = ReliableIn();
    s.incoming.clear();
    s.eventsDirty = false;
    s.readyDirty = true;
    s.sender = StateSender();   // (the server's side starts over: all of our state again)
    for (StateMerge& m : s.peerStates) m = StateMerge();
}

void OnPeerState(State& s, Reader& r, double now) {
    const uint8_t slot = r.U8();
    r.U32();  // age (unused)
    if (r.bad || slot >= kMaxPlayers || static_cast<int>(slot) == s.slot) return;
    if (!s.peerStates[slot].Take(r) || !s.peerStates[slot].Whole()) return;
    const PlayerState& ps = s.peerStates[slot].state;
    PeerView& p = s.peers[slot];
    if (p.samples > 0) {
        const uint32_t newest = p.recent[0].state.seq;
        if (ps.seq <= newest) {
            if (newest - ps.seq < 600) return;   // late or repeated
            p.samples = 0;                       // that player's game restarted: start over
            s.arrivals[slot] = {};
        }
    }
    if (p.samples == 0) s.arrivals[slot] = {};
    s.arrivals[slot].Add(now, ps.seq);
    p.offsetMs = s.arrivals[slot].offsetMs;
    p.delayMs = s.arrivals[slot].DelayMs();
    constexpr int kKept = static_cast<int>(sizeof(p.recent) / sizeof(p.recent[0]));
    const int keep = p.samples < kKept ? p.samples : kKept - 1;
    for (int i = keep; i > 0; --i) p.recent[i] = p.recent[i - 1];
    p.recent[0].state = ps;
    p.recent[0].arrivedMs = now;
    p.samples = keep + 1;
}

void OnRoom(State& s, Reader& r) {
    RoomInfo room = ReadRoom(r);
    if (r.bad) return;
    s.room = room;
    for (int i = 0; i < kMaxPlayers; ++i) {
        PeerView& p = s.peers[i];
        const SlotInfo& info = room.slots[i];
        if (!info.connected) {
            p = PeerView();
            s.peerStates[i] = StateMerge();
            continue;
        }
        p.connected = true;
        p.ready = info.ready != 0;
        p.course = info.course;
        std::memcpy(p.name, info.name, kNameLen);
    }
    if (s.slot >= 0 && s.slot < kMaxPlayers) {
        const bool serverReady = room.slots[s.slot].ready != 0;
        // The server lost our ready (a packet dropped): say it again, now and then.
        if (serverReady != s.ready && !s.readyDirty && NowMs() - s.lastReadySend > 1000.0) s.readyDirty = true;
    }
}

void OnPacket(State& s, const uint8_t* data, size_t size, double now) {
    Reader r(data, size);
    const uint8_t type = r.Header();
    if (type == 0) return;
    s.lastHeard = now;
    s.traffic.in += size;
    switch (type) {
    case kWelcome: {
        const int slot = r.U8();
        if (r.bad) return;
        if (!s.welcomed || slot != s.slot) {
            if (s.slot != slot || !s.welcomed) ResetChannels(s);
            RT_LOGF(RT_TAG_RUNTIME, "online: joined room \"%s\" as player %d\n", s.config.room.c_str(), slot + 1);
        }
        s.welcomed = true;
        s.everConnected = true;
        s.slot = slot;
        s.status = "connected";
        break;
    }
    case kReject: {
        const uint8_t reason = r.U8();
        s.welcomed = false;
        if (reason == kRoomFull) {
            s.status = kRoomFullText;
        } else {
            s.status = "reconnecting";
        }
        break;
    }
    case kRoom:
        if (s.welcomed) OnRoom(s, r);
        break;
    case kPeerState:
        if (s.welcomed) OnPeerState(s, r, now);
        break;
    case kPeerEntities: {
        if (!s.welcomed) return;
        const uint8_t slot = r.U8();
        const uint16_t course = r.U16();
        const uint8_t area = r.U8();
        const uint8_t n = r.U8();
        if (r.bad || slot >= kMaxPlayers || static_cast<int>(slot) == s.slot) return;
        for (int i = 0; i < n; ++i) {
            const EntityState e = ReadEntity(r);
            if (r.bad) break;
            // Another game's report, here already and not old: from before that one took it over (late on the way),
            // this one is no news; nor is a Yoshi let go by one that had stopped running it.
            auto had = s.entitiesIn.find(e.key);
            if (had != s.entitiesIn.end() && had->second.slot != slot && had->second.course == course && had->second.area == area &&
                now - had->second.arrivedMs < 2000.0 &&
                (static_cast<int16_t>(e.gen - had->second.state.gen) < 0 || (e.flags & kEntDone) != 0)) continue;
            RemoteEntity& re = s.entitiesIn[e.key];
            re.state = e;
            re.slot = slot;
            re.course = course;
            re.area = area;
            re.arrivedMs = now;
        }
        break;
    }
    case kPeerEvents: {
        if (!s.welcomed) return;
        const uint32_t ack = s.in.Read(r, [&](const Event& e) { s.incoming.push_back(e); });
        if (r.bad) return;
        s.out.Ack(ack);
        // Acknowledge what we got (piggybacks on our own events if we have any): events only, never a bare
        // acknowledgement (ReliableIn::lastCount). And the rest of ours, if one packet did not hold them.
        if (s.in.lastCount > 0 || s.out.Unsent()) s.eventsDirty = true;
        break;
    }
    default:
        break;
    }
}

void Pump(State& s, double now) {
    if (!s.resolved) return;
    const bool lost = s.welcomed && now - s.lastHeard > kLostMs;
    if (lost) s.status = "connection lost, reconnecting";
    if (!s.welcomed || lost) {
        const double every = s.status == kRoomFullText ? 3000.0 : (lost ? 1000.0 : 500.0);
        if (now - s.lastHello >= every) SendHello(s, now);
        if (!s.welcomed) return;
    }
    if (s.localDirty) {
        bool alone = true;
        for (int i = 0; i < kMaxPlayers; ++i) if (i != s.slot && s.room.slots[i].connected) alone = false;
        if (!s.sender.Due(s.local, alone)) s.localDirty = false;   // nothing the others would see
    }
    if (s.traffic.since == 0) s.traffic.since = now;
    if (now - s.traffic.since >= 30000.0) {
        const double k = 1000.0 / (now - s.traffic.since) / 1024.0;
        RT_LOGF(RT_TAG_RUNTIME, "online: traffic: out %.2f KB/s in %.0f packets/s (state %.2f, entities %.2f, events and others %.2f), in %.2f KB/s\n",
                s.traffic.out * k, s.traffic.packets * k * 1024.0, s.traffic.state * k, s.traffic.entities * k, s.traffic.events * k,
                s.traffic.in * k);
        s.traffic = {};
        s.traffic.since = now;
    }
    if (s.localDirty || now - s.lastStateSend > 250.0) {
        Writer w;
        w.Header(kState);
        s.sender.Write(w, s.local, false);
        SendRaw(s, w);
        s.localDirty = false;
        s.lastStateSend = now;
    }
    if (s.eventsDirty || (s.out.count > 0 && now - s.lastEventSend >= kResendMs)) {
        Writer w;
        w.Header(kEvents);
        s.out.Write(w, s.in.applied);
        SendRaw(s, w);
        s.eventsDirty = false;
        s.lastEventSend = now;
    }
    if (s.entitiesDirty) {
        // As many packets as it takes (a full screen of enemies fits in one or two).
        size_t i = 0;
        do {
            Writer w;
            w.Header(kEntities);
            w.U16(s.entitiesCourse);
            w.U8(s.entitiesArea);
            const size_t at = w.size;
            w.U8(0);
            size_t n = 0;
            // (The server's packet to the others is a byte longer: its sender's slot.)
            while (i + n < s.entitiesOut.size() && n < 200 && w.size + kEntityMost + 1 <= kMaxPacket) WriteEntity(w, s.entitiesOut[i + n++]);
            w.data[at] = static_cast<uint8_t>(n);
            if (n > 0) SendRaw(s, w);
            i += n;
        } while (i < s.entitiesOut.size());
        s.entitiesDirty = false;
    }
    if (s.readyDirty || (s.ready && now - s.lastReadySend > 2000.0)) {
        Writer w;
        w.Header(kReady);
        w.U8(s.ready ? 1 : 0);
        w.U16(s.proposal);
        SendRaw(s, w);
        s.readyDirty = false;
        s.lastReadySend = now;
    }
}

void ThreadMain(State* sp) {
    State& s = *sp;
    uint8_t buffer[2048];
    double lastResolve = -1e9;
    while (!s.stop.load()) {
        double now = NowMs();
        if (!s.resolved) {
            if (now - lastResolve > 2000.0) {
                lastResolve = now;
                Netplay::Address address;
                if (Netplay::ResolveAddress(s.config.server, kDefaultPort, address)) {
                    std::lock_guard<std::mutex> lock(s.mutex);
                    s.server = address;
                    s.resolved = true;
                    RT_LOGF(RT_TAG_RUNTIME, "online: server %s\n", Netplay::ToString(address).c_str());
                } else {
                    std::lock_guard<std::mutex> lock(s.mutex);
                    s.resolveFailed = true;
                    s.status = "can't find server " + s.config.server;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        Netplay::Address from;
        const int n = s.socket.ReceiveFrom(from, buffer, sizeof(buffer), 4);
        now = NowMs();
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.config.lagMs > 0.0) {   // testing: as if the server were that much further away
            if (n > 0 && from == s.server) {
                s.lagIn.push_back({now + s.config.lagMs * 0.5, std::vector<uint8_t>(buffer, buffer + n)});
            }
            while (!s.lagIn.empty() && s.lagIn.front().due <= now) {
                std::vector<uint8_t> bytes = std::move(s.lagIn.front().bytes);
                s.lagIn.pop_front();
                OnPacket(s, bytes.data(), bytes.size(), now);
            }
            while (!s.lagOut.empty() && s.lagOut.front().due <= now) {
                s.socket.SendTo(s.server, s.lagOut.front().bytes.data(), s.lagOut.front().bytes.size());
                s.lagOut.pop_front();
            }
        } else if (n > 0 && from == s.server) {
            OnPacket(s, buffer, static_cast<size_t>(n), now);
        }
        Pump(s, now);
    }
    s.socket.Close();
}

void SendBye(State& s) {
    if (!s.welcomed || !s.resolved) return;
    Writer w;
    w.Header(kBye);
    s.socket.SendTo(s.server, w.data, w.size);   // (past lag=: nothing sends the held-back ones any more)
}

} // namespace

double NowMs() {
    return std::chrono::duration<double, std::milli>(Clock::now() - g_epoch).count();
}

bool LoadConfigFromEnvironment(Config& out) {
    const char* value = std::getenv("NSMBW_ONLINE");
    if (value == nullptr || value[0] == 0) return false;
    const std::string text(value);
    out.server = Field(text, "server");
    if (out.server.empty()) return false;
    const std::string room = Field(text, "room");
    if (!room.empty()) out.room = room;
    out.name = Field(text, "name");
    if (out.name.empty()) out.name = Netplay::DeviceName();
    int world = 0, level = 0;
    const std::string course = Field(text, "course");
    if (std::sscanf(course.c_str(), "%d-%d", &world, &level) == 2 && world >= 1 && level >= 1) {
        out.course = static_cast<uint16_t>(((world - 1) << 8) | (level - 1));
    }
    out.autoReady = Field(text, "ready") == "1";
    out.autopilot = Field(text, "autopilot") == "1";
    out.lagMs = std::atof(Field(text, "lag").c_str());   // testing: simulated ping, ms
    if (out.lagMs > 0.0) RT_LOGF(RT_TAG_RUNTIME, "online: simulating %.0f ms of ping\n", out.lagMs);
    return true;
}

bool Start(const Config& config) {
    if (g_state.load() != nullptr) return true;
    auto* s = new State();
    s->config = config;
    if (!s->socket.Open(0)) {
        RT_LOGF(RT_TAG_RUNTIME, "online: can't open a UDP socket\n");
        delete s;
        return false;
    }
    if (config.autoReady) {
        s->ready = true;
        s->proposal = config.course;
        s->readyDirty = true;
    }
    g_state = s;
    g_active.store(true);
    s->thread = std::thread(ThreadMain, s);
    s->thread.detach();
    static const int leaveAtExit = std::atexit(Leave);   // (once, however often online play is turned on)
    (void)leaveAtExit;
    RT_LOGF(RT_TAG_RUNTIME, "online: server %s, room \"%s\", name \"%s\"\n", config.server.c_str(), config.room.c_str(),
            config.name.c_str());
    return true;
}

bool Active() {
    return g_active.load(std::memory_order_relaxed);
}

const Config& GetConfig() {
    static const Config empty;
    const State* s = g_state.load();
    return s != nullptr ? s->config : empty;
}

void GetView(View& out) {
    out = View();
    State* sp = g_state.load();
    if (sp == nullptr) return;
    State& s = *sp;
    std::lock_guard<std::mutex> lock(s.mutex);
    const double now = NowMs();
    out.everConnected = s.everConnected;
    out.connected = s.welcomed && now - s.lastHeard <= kLostMs;
    out.localSlot = s.slot;
    out.status = s.status;
    out.roomFull = s.status == kRoomFullText;
    out.noSuchServer = !s.resolved && s.resolveFailed;
    out.proposedCourse = s.room.proposedCourse;
    out.started = s.room.started != 0;
    out.sinceHeardMs = s.everConnected ? static_cast<uint32_t>(now - s.lastHeard) : 0;
    for (int i = 0; i < kMaxPlayers; ++i) { out.peers[i] = s.peers[i]; out.peers[i].slot = i; }
}

void SubmitLocalState(const PlayerState& state) {
    State* const s = g_state.load();
    if (s == nullptr) return;
    std::lock_guard<std::mutex> lock(s->mutex);
    s->local = state;
    s->localDirty = true;
}

void SendEvent(const Event& event) {
    State* const s = g_state.load();
    if (s == nullptr) return;
    std::lock_guard<std::mutex> lock(s->mutex);
    if (!s->welcomed) return;   // not in a room: nobody to tell (a rejoin replays the course)
    s->out.Push(event);
    s->eventsDirty = true;
}

void SetReady(bool ready, uint16_t proposal) {
    State* const s = g_state.load();
    if (s == nullptr) return;
    std::lock_guard<std::mutex> lock(s->mutex);
    s->ready = ready;
    s->proposal = proposal;
    s->readyDirty = true;
}

bool PopEvent(Event& out) {
    State* const s = g_state.load();
    if (s == nullptr) return false;
    std::lock_guard<std::mutex> lock(s->mutex);
    if (s->incoming.empty()) return false;
    out = s->incoming.front();
    s->incoming.pop_front();
    return true;
}

void SubmitEntities(uint16_t course, uint8_t area, const std::vector<EntityState>& entities) {
    State* sp = g_state.load();
    if (sp == nullptr) return;
    std::lock_guard<std::mutex> lock(sp->mutex);
    State& s = *sp;
    // The last ones not sent yet (two frames close together): kept, but for those reported anew. What
    // changed is only offered once, then not again for half a second.
    std::vector<EntityState> waiting;
    if (s.entitiesDirty && s.entitiesCourse == course && s.entitiesArea == area) waiting = std::move(s.entitiesOut);
    s.entitiesOut = entities;
    for (const EntityState& old : waiting) {
        const bool again = std::any_of(entities.begin(), entities.end(), [&](const EntityState& e) { return e.key == old.key; });
        if (!again) s.entitiesOut.push_back(old);
    }
    s.entitiesCourse = course;
    s.entitiesArea = area;
    s.entitiesDirty = !s.entitiesOut.empty() && course != kNoCourse;
}

void ForEachRemoteEntity(double maxAgeMs, const std::function<void(const RemoteEntity&)>& fn) {
    State* const s = g_state.load();
    if (s == nullptr) return;
    const double now = NowMs();
    std::lock_guard<std::mutex> lock(s->mutex);
    for (auto it = s->entitiesIn.begin(); it != s->entitiesIn.end();) {
        const double age = now - it->second.arrivedMs;
        if (age > kForgetEntityMs) {   // (not maxAgeMs: another caller may want older ones)
            it = s->entitiesIn.erase(it);
            continue;
        }
        if (age <= maxAgeMs) fn(it->second);
        ++it;
    }
}

void Leave() {
    State* s = g_state.load();
    if (s == nullptr) return;
    {
        std::lock_guard<std::mutex> lock(s->mutex);
        SendBye(*s);
    }
    s->stop.store(true);
}

void Stop() {
    if (g_state.load() == nullptr) return;
    Leave();
    // Its thread may still be looking the server up (seconds, for a name that does not answer), so it is
    // not waited for: it closes the socket as it ends. The state itself stays (a few KB), as another
    // thread may be reading it right now.
    g_active.store(false);
    g_state.store(nullptr);
    RT_LOGF(RT_TAG_RUNTIME, "online: disconnected\n");
}

} // namespace OnlineClient
