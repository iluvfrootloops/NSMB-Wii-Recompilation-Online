#pragma once

// Online play's connection to the dedicated server (online/server). A thread of its own owns the
// socket; the game thread only ever copies data in and out under a short lock, so a slow, lossy or
// dead connection can never hold a frame up.
#include "online/online_protocol.h"
#include "online_playback.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace OnlineClient {

struct Config {
    std::string server;   // "host[:port]"
    std::string room = "default";
    std::string name;
    uint16_t course = OnlineProto::kNoCourse;  // course to propose when ready (world << 8 | level)
    bool autoReady = false;                    // ready as soon as connected (testing / quick start)
    bool autopilot = false;                    // testing: drive the menus and play by itself
    double lagMs = 0.0;                        // testing: simulated ping (half on the way out, half back)
};

// NSMBW_ONLINE="server=1.2.3.4:52140;room=fun;name=Mario;course=1-1;ready=1". False when unset.
bool LoadConfigFromEnvironment(Config& out);
bool Start(const Config& config);
bool Active();
const Config& GetConfig();

// One received state of another player, with the local time it arrived.
struct Sample {
    OnlineProto::PlayerState state;
    double arrivedMs = 0;
};

struct PeerView {
    bool connected = false;
    bool ready = false;
    uint16_t course = OnlineProto::kNoCourse;
    char name[OnlineProto::kNameLen] = {};
    int samples = 0;           // newest first in `recent`
    Sample recent[16];
    int slot = 0;
    double offsetMs = 0;       // the sender's clock, and how far behind it to show them (online_playback.h)
    double delayMs = 70.0;
};

struct View {
    bool connected = false;    // welcomed and heard from recently
    bool everConnected = false;
    int localSlot = -1;
    std::string status;        // for the overlay
    bool roomFull = false;     // why not connected: the room has all its players,
    bool noSuchServer = false; // or the server's name can't be found
    uint16_t proposedCourse = OnlineProto::kNoCourse;
    bool started = false;      // the room is playing proposedCourse
    uint32_t sinceHeardMs = 0;
    PeerView peers[OnlineProto::kMaxPlayers];
};
void GetView(View& out);

double NowMs();

// Game thread -> network thread.
void SubmitLocalState(const OnlineProto::PlayerState& state);
void SendEvent(const OnlineProto::Event& event);
void SetReady(bool ready, uint16_t proposal);
void Leave();
// Leaves the room and ends the connection: Start can make another.
void Stop();
// Network thread -> game thread: the next world event from the server, in order.
bool PopEvent(OnlineProto::Event& out);

// The things (enemies, platforms, items) this player simulates in `course`/`area`, sent as they are.
void SubmitEntities(uint16_t course, uint8_t area, const std::vector<OnlineProto::EntityState>& entities);
// What the others simulate: the newest report of each thing, with who sent it and when it arrived.
struct RemoteEntity {
    OnlineProto::EntityState state;
    uint8_t slot = 0;
    uint8_t area = 0;
    uint16_t course = OnlineProto::kNoCourse;
    double arrivedMs = 0;
};
// Calls fn for every report newer than maxAgeMs (at most a second: older ones are forgotten).
void ForEachRemoteEntity(double maxAgeMs, const std::function<void(const RemoteEntity&)>& fn);

} // namespace OnlineClient
