#pragma once

#include "wii_remote_input.h"

#include <cstdint>
#include <string>

union SDL_Event;

// Online play inside the game (online_client.h is the connection).
//
// Each client plays the course as an ordinary one-player game: its own player is player 1, so the
// camera, deaths, the goal and item rules are the game's single-player ones, and nothing about the
// other players can move the camera. The other players are puppets: real player actors in slots 2-4
// that are never "entered" (the camera, the player count and game-over logic ignore them), whose
// physics never run. Each frame a puppet is posed from the network (position, facing, power-up,
// animation), interpolated a few frames behind. Puppets only touch the local player, never enemies
// or items, so nothing on this client can be killed, collected or hit twice.
//
// The shared world: course sprites taken for good (enemies, coins, ...), background tiles changed
// (blocks hit or broken, tile coins), all de-duplicated by the server, which replays them to anyone
// entering the course later.
namespace OnlineGame {

// Starts online play if NSMBW_ONLINE is set (before the guest starts).
void StartFromEnvironment();
bool Active();
// The file select's Couch / Online button (netplay_ui.cpp): online play turned on, with nobody in a
// course, and off again. Start is false when it can't open a connection at all.
bool Start(const std::string& server, const std::string& room, const std::string& name);
void Stop();

// Once a frame on the game thread (kpad.cpp's OnGameThread).
void OnFrame();
// Every Wii Remote read in normal play (NetplayUi::FilterGameInput): the test autopilot's presses.
void FilterInput(uint32_t chan, WiiRemoteInput::KpadSample& sample);
// Inside the ImGui frame: the online status in a corner; on the file select one line under everything.
void DrawOverlay(bool fileSelect);
// Hotkeys (F7 ready, F5/F6 pick the course): true when the event was ours.
bool HandleSdlEvent(const SDL_Event& event);

// Newer's world map: the character of another player's figure there (-1: the map's own figure; figure 0: the
// one being made now), and that one's actor (0 none).
int MapFigureCharacter(uint32_t figure);
uint32_t MapFigureBeingMade();

} // namespace OnlineGame
