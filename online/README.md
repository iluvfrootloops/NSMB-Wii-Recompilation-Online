# Online play for the NSMBW / Newer recompilation

Players: see `dist-files/ONLINE-README.txt`. (The paths below are those of the working folder this was developed in.)

| Path | What |
|---|---|
| `src/` | The recompilation source (github.com/WitherBlitz/NSMB-Wii-Multiplayer-Recompilation @ ed7b46f) with the online module added |
| `src/runtime/src/online/` | **New**: `online_protocol.h` (wire format), `online_client.*` (network thread), `online_game.*` (in-game hooks) |
| `server/` | Dedicated server (`server.cpp`, `build.sh` -> `server/bin/nsmbw-server.exe`) |
| `dist/NewerOnline/` | Playable package (`tools/make-dist.sh`), launchers from `dist-files/` |
| `game/`, `game-newer/` | Newer's main.dol + RELs and their prelinked form (the build input) |
| `toolchain/` | llvm-mingw, CMake, Ninja, .NET 8 used for the build |
| `tools/` | Test and analysis scripts (below); `tools/research/`: reading the game's code and levels |
| `fresh/` | The current build, as delivered |
| `snapshots/`, `source-history/` | Earlier states to go back to |
| `testrun/c1..c8` | Eight isolated test clients (own saves) |
| `logs/` | Build logs, server logs, screenshots |

Changes to existing source files (one call each): `main.cpp` (start), `hle/input/kpad.cpp`
(`OnlineGame::OnFrame` once a frame), `netplay/netplay_ui.cpp` (input filter, overlay),
`settings_overlay.cpp` (hotkeys).

## Design

- **No lockstep, no host.** Each game runs an ordinary 1-player game: the local player is player 1,
  so the camera, deaths and the goal are the game's own single-player ones. Nothing waits on the
  network: the client's socket lives on its own thread; the game thread only copies data under a
  short lock.
- **Remote players** are extra `dAcPy_c` actors (players 2-4) created when a course area loads. They
  never run their own logic (`daPlBase_c::execute`/`preExecute`, `dAcPy_c::postExecute` hooked): each
  frame they are posed from the network (position, speed, angle, direction, power-up, animation and
  frame), shown ~70 ms in the past and interpolated between snapshots. Hidden (and not drawn, not
  touching anything) when that player is elsewhere. Collisions involving them only with the local player.
  Their body collision box (`+0x148`) is put back in the collision list each frame they are shown
  (`dCc_c::entry`; the player's own execute, which they skip, normally keeps it there).
- **Player vs player (each game owns its own player; nothing is pushed into another game):**
  - No side-to-side pushing: `daPlBase_c::setCcPlayerRev` is skipped when a remote player is involved.
  - Landing on a remote player's head works as in couch co-op: the game's own `setPlayerJumpDai`
    (`daPlBase_c::StateID_PlayerJumpDai`, a few frames on the head, then a hop, higher with jump held,
    again and again while they stay underneath). That player is sent `kEvPlayerHit` (stomped) and its own
    game squashes it (`setStampReduction`). The stand-in's squash timer (+932, which blocks another
    landing while it runs) is counted down by the online code, as stand-ins skip the player's execute.
  - A ground pound (the local attack box `+0x12AC` with attack kind 7) on a remote player's body sends
    `kEvPlayerHit` (ground-pounded); its game does what `ccCheckAttack` does to the one underneath:
    `dAcPy_c::setDamage(attacker, 5)` (a knock, no power-up lost) then `setHipAttackDamagePlayer`.
    The pounder gets `setVsPlHipAttackEffect`.
  - A block's bounce (profile 59) puts its tile back as it ends. Every game plays the hit, but only the
    hitter's sends that tile (`playedBounces`); one coming in where our own block still bounces waits for its
    end (`ownBounces`, `heldTiles`). Else a coin brick pounded with Down held never ran out.
  - A coin brick pounded with Down held on is hit again as each bounce ends (`SitOnCoinBrick`), by the game's
    own block hit, whose count and time (280 frames from the first hit) end it.
  - Ground pounds landing together (couch co-op's POW: the screen shakes, enemies on it are hit;
    `Online_HipAttackQuake`, `ApplyHipQuake`) count only if the two land within `kHipTogetherX` across and
    `kHipTogetherY` up or down (32 tiles, 512 units, each) of each other; the landing place goes in the event's d/e.
  - What a remote player does to the local one here (riding, stomping, ground-pounding, damage or a
    crush by it: `setDamage`, `setForcedDamage`, `setBgPressReq`) is not done here; its game sends it.
  - The server passes `kEvPlayerHit` to that one player only, live.
  They are not "entered" players, so the game's player count, camera and HUD logic stay 1-player.
  Their power-up form is applied with the game's own setter (`dAcPy_c` vtable +228, 0x801467B0;
  the current power-up is `+0x1090`).
- **Enemies (and other moving course sprites of the enemy kind) are simulated by one player each:** the
  player nearest to it in that area (kept while about as near, so it does not flip). That player sends
  its position, speed and direction ~20 times a second (`kEntities`, relayed by the server to the
  others in the course); the others glide their copy there. Ownership moves as players move.
- **Items** (`EN_ITEM`, profile 60: power-ups and block coins) made by a player's game are announced
  (`kEvSpawn`: profile, settings, position) and made in the others' games too; the spawner simulates
  them and streams their position. Taken by anyone (vanishing next to that player) = a kill event;
  the server accepts one, the others' copies go away.
- **Remote players look like themselves and carry their names:** each puppet is made with the
  character that player plays (`daPyMng_c::mPlayerType[n]` set from their state before `dAcPy_c` is
  created; in Newer that is Mario for everyone), and the overlay draws their room name in small text
  over their head, placed with the course camera (`dBgParameter_c` 0x80429E00: +0x38 screen left, top,
  width, height) and the power-up's height.
- **Item boxes give one power-up per player in the course:** `daEnBlockMain_c::playernumber_set`
  (0x80022390) answers "players in this course - 1", so the game's own multi-item code
  (`dEnemyMng_c::multi_item_set`) pops that many, as in local multiplayer.
- **Shared world, server-authoritative where it matters:**
  - Course sprites taken for good are sent as *kill* events keyed by (area, sprite type, x, y):
    enemies the moment they die in any player's game (`dEn_c` +0x390, set by `dEn_c::preExecute` when
    it starts the death state; fireballs, shells and stomps alike, also enemies another player runs,
    and also when they then fall off the screen and are only scrolled out), and other sprites when
    taken (`fBase_c::deleteRequest`/`deleteActor` near the local player, not scroll-outs or teardown). The server accepts the first report only (no double collection), then
    tells everyone in that course; their copy is removed and never spawned again.
  - Background tile changes (`dBg_c::BgUnitChange`: hit/broken blocks, tile coins) are replayed.
  - Block hits (`dBlockMng_c` 0x800883E0, from `dBc_c::setHatenaBlockHit`/`setBreakBlockHit`) are sent
    (as a live `kEvShot` tagged 0xB10C in b, so the server passes it on) and played in the other games:
    the block bounces (EN_BLOCK) or breaks (EN_BKBLOCK) there too and stays solid meanwhile. The tile the
    hitter's bounce takes away (flagged 0x10000 in kEvTile's c) is not applied where the hit was played.
    Items, coins and eggs made by a played hit are deleted (the hitter's game sends its own).
  - Event flags (switches, triggers) are synced per area by diffing `dSwitchFlagMng_c`'s flags.
  - Midway point (`dCyuukan_c::setCyuukanData`) is given to everyone; goal grabs are announced.
  - Star coins: the course's star coin slots (0x803741B0, u32[3], 4 = not taken; the HUD and the
    course-clear save read them) are watched; one taken is sent as a *star coin* event (the server
    keeps the first, replays it to late joiners) and every player in the course gets it marked as
    theirs. Each player still has to clear the course for it to go into their save, as usual.
  - Red coins: shared (the user's word, 2026-12-31). The ring gone through by one player is gone through in
    every game, a coin one player takes counts for everyone, and each game makes its own player's reward
    when its count reaches eight. `RedTick` watches the ring's state (`daEnRedRing_c::StateID_Kill`
    0x80B1A7D0 = gone through; its actor going is only its time running out) and `SpriteTaken` the coins;
    both go out as `kEvKill` with tag `kKillRed`, which the server passes on every time and does not keep
    (a ring can be tried again after the area is re-entered). `ApplyRed` puts the ring or coin on our
    player (`touchActors`) until the game itself takes it, so the game's own count, sounds and numbers run.
    The ring's event flag (found as the one bit it sets; told with the ring) is synced like any flag, but
    its going out by another game's word is held (`redOffHeld`, 45 to 150 frames) until the coins owed are
    taken: the game that takes the eighth ends the ring half a second before its word of that coin arrives.
    The reward for all eight is made by each game for its own player (mushroom, flower or 1-up by that
    player's power-up) and is never shared: it is recognised as made while a red coin (profile 409) or the
    ring (495) runs (`dActor_c::preExecute` 0x800643F0 notes the actor running) or within 3 frames of one
    going. After a failed attempt the game removes the ring for that visit: its own rule, the same in every game.
    Test: `tools/redcoins/red.sh` (1-1: ring at 4760,-336, coins at x 4840 to 5296).
  - 1-ups: lives go by character (`daPyMng_c::addRest` 0x80060460); a life the game would give a
    stand-in (players 1-3 here) is not given, so only whoever took a 1-up gets it.
  - The course goes on while a player dies, enters a pipe or grows: the game stops every actor but
    the player then (the execute-stop byte `dActor_c` reads in `preExecute`); online, only this game's
    own player keeps that stop (alone in the area or not), so enemies, items and platforms never stand
    still. The one exception is a boss fight's intro, which stops actors as in single player (letting
    them run through it crashed later arrivals).
  - Late joiners and players restarting the course get the course's current state from the server.
- **Enemies show their state:** each followed enemy sends its state (`sStateMgr_c` at +0x394, state
  ids are the same addresses in every game) and its facing (angle Y); the others change their copy to
  that state (`dActorMultiState_c::changeState`), so Koopas turn, go into their shell and slide when
  kicked or thrown everywhere, not only move. States that end or carry an enemy (death, eaten, held,
  frozen) are left to each game.
- **Fireballs, ice balls, hammers:** a player's fireball (profile 105) or ice ball (104, ice flower and
  penguin suit; both from `dAcPy_c::createFireBall`) or Newer hammer-suit hammer (115, from its patch of
  that function) is sent as a *shot* event and made in the other games for that player's stand-in (it
  bounces and hits as there, the hit counting where it lands). A hammer is given its thrower as Newer's
  throw does (+1104 id, +1112 number + 256, scale, vtable +140).
- **Frozen enemies:** an enemy's `StateID_Ice` is a shared state: the other games' copies freeze in their
  own ice block, which is moved along with the runner's (carried, thrown). A copy is never taken out of
  its ice by the runner; it thaws by itself. An enemy (or its ice block) our player holds is ours to run,
  and a frozen or flying enemy (speed > 1.5) is not taken over for being nearer.
- **Yoshi:** a Yoshi is one entity keyed by its egg (an egg out of a block, profile 330, is a shared
  item: every game hatches it, and one whose colour came out different is made again in the colour of
  the game running it). The game running it (its rider's, else the course's entity owner) sends it,
  the others follow; it stays when a player dies and comes back while anyone has the course loaded,
  and is gone for everyone only when it is gone for good in the game running it. A Yoshi licking,
  swallowing and spitting out another player is sent to that player's game (`setEatTongue` /
  `setEatMouth` / `setEatSpitOut` on its own player with its copy of the Yoshi, after linking the two
  the way Yoshi's own tongue does: player +872 = the Yoshi's id, +876 = 1 tongue / 2 mouth, Yoshi
  +5408 = the player's id; without that link the `PlayerEat` state lets go at once). Riding is status
  bit 75. A ridden Yoshi is sent with `kEntRidden` and its model's animation, speed and frame; the
  other games skip its own update (`daPlBase_c::execute` 0x80046BB0) and pose it, so it walks, jumps,
  sticks out its tongue and holds a mouthful exactly as in the rider's game. The rider's own pose on a Yoshi
  is a ride animation (`dPyMdlBase_c::setRideAnm` 0x800D65E0: the model's anim id is then -1, the ride
  animation's at +0x15C); it is sent as `0x8000 | id` and played on the stand-in the same way. A stand-in in a ride animation next to a
  Yoshi gets the riding status (status 75, the Yoshi's id at +4104, what `dAcPy_c::getRideYoshi` reads), so
  the game seats and draws it as a rider (`executeLastPlayer` -> `setYoshiBackPos`: on the saddle, far leg
  behind the Yoshi); the Yoshi takes the stand-in's x and depth (z 3000, as the rider's game puts it).
  A Yoshi nobody rides runs in every game (so anyone can get on), but plays the animation of the game
  running it and keeps that game's position and facing (its own moves here are undone each frame). `setRideOnYoshi`
  (0x801399A0) refuses a Yoshi someone else rides; if two players got on at once before hearing of
  each other, the higher slot gets off (`setRideOffPlayer`).
  The game that made a Yoshi sends it until another game runs it (the nearest player's game may not
  have made it yet). The copy of a Yoshi another player rides catches nothing with its tongue
  (`daYoshi_c::setHitTongueActor` 0x8014ED90) and can't eat our player (`setEatTongue`); what it eats
  comes from the rider's game. Landing on such a copy is landing on a ridden Yoshi (`ccCheckStamp`
  0x80141A60 sees the rider's id at Yoshi +5412), so a player bounces off instead of being seated in it.
  The tongue: a ridden Yoshi is sent with `kEntTongue` while its eat state (daYoshi_c +0x150C) is
  `StateID_Eat`; its copy is put in that state too (`changeEatState` 0x8014ED00; `setEatAction` waits for a
  rider's button) and runs its eat state each frame (`executeEatState` 0x8014ECE0), so the tongue goes out and
  back as there (model +660 = 1). A stand-in let go of by a Yoshi (spat out) goes back to its walk state the
  next frame (a state change made inside the game's own is lost) and its body's collision marks are cleared.
- **Carrying players:** a spin next to another player lifts them (`dAcPy_c::isSpinLiftUpEnable`
  0x8012F1A0 answers yes for a stand-in, which otherwise waits in a demo state); the lift and the
  throw or drop (with the throw speed, `setThrowActor`'s +268 / +236) go to the lifted player's game,
  which lifts its own player by the lifter's stand-in (`setSpinLiftUpActor`, the stand-in holding it).
  On the lifter's screen the held stand-in is put over the lifter's head (`getLiftUpOffset`
  0x8012DE20) every frame right after the lifter's own update, not where the lifted player's game
  last reported it, so it never trails behind, whatever the ping. Two players lifting each other at
  once: the lower slot's lift stands; the other game lets go of its own lift
  (0x8012E510) and is lifted. A throw, drop or Yoshi spit leaves the stand-in in a state (and a
  "thrown by" link, +0x3A8, with a timer its own update would count down) it runs none of its own to
  end: it is put back to how it waited (its state +0x1494 and status words +0x1014 as first seen),
  so the others can land on it again. A thrown player's own game only hears of the throw half a ping
  later (and is shown a little after that): until its reports stop saying *carried* (a player-state
  flag, `kPsCarried`), the thrower's game moves the stand-in along the throw itself, then eases the few
  pixels of difference away instead of snapping it back onto the thrower's head.
- **Two others, one holding the other up:** each state says who holds its player, or whom it holds (the upper
  four bits of `autoFlags`, slot + 1). A third game keeps the held one's stand-in on the holder's head
  (`HolderOf`, `PosePuppet`): from the holder's word that the lift is on, to the held one's that it is over.
- **Course reset:** once every player has left a course (to the map, or by dying, which goes to the
  map) for 2 s, the server forgets it (`kCourseResetMs`): kills, blocks and item boxes, switches, red
  coins, star coins and midway. Each game drops what it knew of a course whenever it enters it from
  outside; the server replays what still stands, so a course somebody stayed in keeps its state.
- **Course timer:** stand-ins wait in a demo state, and players in a demo (`daPlBase_c::onDemo`, a
  bit per player in the mask at 0x80429CD8) stop the timer (`daPyMng_c::update` -> `dStageTimer_c` +12),
  so their bits are taken out each frame. Each report carries the timer (`dStageTimer_c` +4, protocol 8; none while its player is in a demo or at the goal, and a player who cleared the course is not followed);
  a game with more time left than another player in the course takes the lowest: the course's timer
  runs from the first player in.
- **Squash:** a stand-in landed on squashes and springs back (`calcReductionScale` run for it, its
  squash timer +932 counted down).
- **Out of a Yoshi's mouth:** the rider's game decides. A swallowed player struggling (0x8014EEF0, from
  `executeState_PlayerEat`) used to be freed by its own game's copy of the Yoshi, and stayed in the mouth in
  the rider's. Now it asks (player act 10, `kActLetOut`), the rider's Yoshi spits, and that comes back as a
  spit. Also asked when the player could not be eaten (riding, no such Yoshi) or left the state; the rider's
  game tells when its Yoshi lost them (`CheckWeAte`); no answer in 2 s, or no rider: out by itself.
- **Yoshi:** a rider can't be eaten (stand-in's +0x36D 0 while its report has a ride animation); the
  cheeks (`dYoshiMdl_c` +380 bit 8, mouth full) are sent (`kEntMouthFull`) and shown on the copies.
- **Nothing is made while a course goes away** (stand-in Yoshis, items, fireballs): an actor made then
  kept the stage from ever going (black screen after a death next to a ridden Yoshi).
- **Flagpole:** each game keeps its own (`daEnGlpole_c`, profile 151, is enemy-kind but never synced),
  so one player's goal leaves the pole and its flag up for the others; another player's stand-in at
  our pole is no goal here (`daPlBase_c::setDemoGoal` skipped for stand-ins). Each player clears the
  course on their own.
- **Name tags** stay on the screen edge with an arrow while that player is off the screen. The tag
  of the player holding you goes above you, not between the two of you.
- **Poses:** besides the main animation and frame, each report carries the upper-body animation (the
  carrying arms-up, `dPyMdlBase_c` +0x158 / `setBodyAnm` 0x800D6200) and the riding animation (main
  animation -1, `setRideAnm`), so a carrier, a Yoshi rider and the rest look as in couch co-op.
- **Who runs an enemy (ownership generations):** every enemy report carries a generation. The
  player nearest an enemy runs it; a player whose own player hits it (a stomp, a kick, also while
  carrying someone) takes it over at once with a higher generation, so the hit's result (Koopa to
  shell, shell kicked) is what everyone sees, not undone by the previous runner's older reports.
  Reports with an older generation are dropped; an enemy whose state stays different from its
  runner's for 20 frames is set to the runner's.
- **Reliability:** player states are unreliable (newest wins); world events go through a small
  acked, resent, in-order channel. The server drops a silent client after 6 s; the client rejoins by
  itself. A crashed or frozen client affects nobody else.

## Building

Full build (needed when hooks are added/removed: the translator must re-route calls):

    $env:PATH="C:\Program Files\Git\usr\bin;$env:PATH"
    online\src\projects\nsmbw\tools\rebuild-all.ps1 -Newer <root>\game-newer -Threads 12 -Jobs 12

Runtime-only change: `toolchain/Ninja/ninja.exe -C src/native-build-newer` (with llvm-mingw's bin on
PATH), ~15 s. Then `tools/setup-testrun.sh` (test clients) / `tools/make-dist.sh` (package).
Server: `sh server/build.sh`. Options: `--port N` (52140). (`--bubbles x` of older builds is taken and ignored: the bubble feature was removed
2026-12-31, its code is kept in `..\..\bubble-feature-saved\`.)

## Testing

- `python tools/server_test.py 127.0.0.1:52141` against a server on that port: the server's checks; `tools/protocol_test.cpp`: the messages' own, without a server
  (rooms, full room, state relay, dedup, item spawns, player hits, entity relay, reliable resend,
  timeouts, rejoin, start). Protocol version 8: server and games must be from the same build.
- `tools/run-clients.ps1 -Count 4 -Modes 1,3,1,2 -Seconds 340 -Shots 240,285 -FreezeClient 2 -FreezeAt 150 -CrashClient 1 -CrashAt 270`
  starts the server and N clients with `NSMBW_ONLINE=...;ready=1;autopilot=M` and debug logs
  (`NSMBW_ONLINE_DEBUG`), takes screenshots into `logs/`, freezes / kills a client.
  Client logs: `testrun/cN/UserData/NewerWiiSaveData/Logs/*/console.log` (`online:` lines).

`NSMBW_ONLINE` keys: `server=host[:port]`, `room=`, `name=`, `course=W-L`, `ready=1`, `autopilot=1..4`
(1 run right, 2 stand and hop, 3 walk back and forth, 4 take a Fire Flower and stand). With
`ready=1` the clients enter the course by themselves: the server's START (or, for a late comer, the
room's running course) is started from the world map with `dInfo_c::startGame`; nobody has to press
anything. Check a run with `grep "online: starting"` in each client log. Modes 5 (Fire Flower, run
right shooting), 6 (stand still) and 7 (Fire Flower, stand shooting) are for the scripted tests;
mode 9 takes the menus and the way into the course, then the player is yours to play by hand.

`script=entry:frame:action/...` (run-clients `-Scripts`, one per client; `/` between steps): at that
frame of the n-th time in a course, `goto` (glide to the other player furthest on, over the course,
then held there 3 s for the camera), `pit` (straight down out of the course), `onhead` (dropped on the
other player's head), `pound` (the same, ground-pounding), `down` (hold down 1.5 s: into a pipe), `toX_Y` (glide to course position X,Y,
e.g. `to1784_-380`, the first star coin of 1-1), `stompP` / `touchP` (dropped on / held on the nearest
actor of profile P), `rightN` / `leftN` (walk N frames), `runN` (run right N frames, run button held), `powerN` (power-up N: 1 mushroom, 2 fire flower),
`shoot` (tap the run button: a fireball), `yoshi` / `egg` (a Yoshi / a Yoshi egg out
next to us), `mount` (onto the Yoshi), `tongue` (Yoshi's tongue), `spin` (a spin, run button held:
lifts a player next to us), `grabN` (go next to the other player, spin once standing there, hold it N
frames more), `p2near` / `p2above` / `p2<buttons>N` (with `coop=1`: player 2 next to / over us, or
remote 2's buttons r l j u d held N frames). `coop=1` (with `NSMBW_INPUT_SCRIPT=99999999:A:1:2` and
`NSMBW_SCRIPT_REMOTES=2`, or `capture.ps1 -Coop`) makes the game a couch co-op one with Luigi on a
second remote, to see how the game itself does carrying, Yoshi and head hops. `trace=3` logs our
player's states (and player 2's with `coop=1`) and Yoshi and seat details; `trace=4` logs a snapshot of
every synced enemy every 15 frames (compare two clients with `python tools/snapdiff.py c1.log c2.log`).
`tools/watch-session.ps1 [-Count 2]` starts games only you play (nothing automatic) and screenshots and
logs them into `logs/watch/` until you close them. `area=N` / `entrance=M` start the course elsewhere
(testing). `tools/level_sprites.py course.arc [type...]` lists a course's sprites.
`tools/capture.ps1` runs its own server on port 52141 and takes screenshots once a log line shows up
(`-WaitFor`); `python tools/sheet.py out.png first last step x0 y0 x1 y1 width` puts them side by side.
`trace=<profile>` logs where actors of that profile
are; `trace=1` logs every actor another player's game moves here. `offline=1` takes the autopilot into
the course with nothing online (to compare with the plain game). Autopilot test windows ignore the
real keyboard and controllers. `olddeaths=1` turns the death-flag kill
reports off (the old behaviour) to show what the tests catch.

Scripted tests (both automatic, nobody touches the windows):
- Enemies defeated stay defeated for players further back, and after dying and coming back:
  `run-clients.ps1 -Count 2 -Modes 5,6 -Scripts '','1:2400:goto/1:3300:pit/2:300:goto' -Seconds 200`
  then `python tools/check-kills.py`: every enemy that died in one game (its dead flag, logged as the
  truth whether reported or not) must never be made again in another game. With `-Extra ';olddeaths=1'`
  it fails (27 deaths, none reported, 12 respawned for player 2); with the fix it passes (26 of 26).
- Stomp and ground pound: `run-clients.ps1 -Count 2 -Modes 6,6 -Scripts '','1:100:onhead/1:250:pound/1:400:onhead' -Seconds 70`;
  player 2 logs `we stomped on player 1` / `we ground-pounded player 1`, player 1 `player 2 stomped on
  us` / `ground-pounded us`. (Player 1 stands at the start, where the first Goomba gets it ~9 s in.)
- Pipes and other areas: `run-clients.ps1 -Count 2 -Modes 6,6 -Scripts '1:150:to1408_-470/1:450:down','1:600:to1408_-470/1:900:down' -Seconds 80`
  (both go down 1-1's first pipe, player 1 first): each logs `course init: entries 1 0 0 0` and
  `course 1-1 area 3`; the HUD has one counter, no extra players, and each sees the other in the
  room under the pipe (not at the course's start). Before the fix the game marked the puppets'
  slots as playing (`entries 1 1 1 1`) and made real players 2-4 there (their HUD counters, invisible
  players the camera waited for), and the area sent stayed the old one.
- Star coins: `run-clients.ps1 -Count 2 -Modes 6,6 -Scripts '1:200:to1784_-380' -Seconds 75`;
  player 1 logs `we took star coin 1`, player 2 `player 1 took star coin 1: ours too` and
  `star coin 1 counts here`, and its HUD shows the coin as collected while the coin is gone from its course.

- Fireballs: `run-clients.ps1 -Count 2 -Modes 7,6 -Seconds 60 -Shots 50`: player 2's screen shows
  player 1's fireballs.
- Koopa states: `run-clients.ps1 -Count 2 -Modes 6,6 -Scripts '1:150:to1300_-480/1:400:stomp54/1:460:stomp54/1:600:right40' -Seconds 70` (54: Koopa);
  player 2 logs `enemy ... daEnNoko_c::StateID_Walk -> daEnShell_c::StateID_Sleep, as in player 1's game`.
- Yoshi eats a player: `run-clients.ps1 -Count 2 -Modes 6,6 -Scripts '1:150:yoshi/1:260:mount/1:450:tongue/1:650:tongue','1:120:to428_-600' -Seconds 75`;
  player 1 logs `player act 1/3/4 to player 2`, player 2 `player 1's Yoshi licks us` / `swallows us` /
  `spits out us`.
- Lifting a player: `run-clients.ps1 -Count 2 -Modes 6,6 -Scripts '1:200:to296_-624/1:400:spin/1:480:right50','1:100:to320_-624' -Seconds 70`;
  player 2 logs `player 1 lifts us`, `we go to state dAcPy_c::StateID_CarryPlayer` (with `trace=3`),
  then `player 1 lets go of us (dAcPy_c::StateID_RollSlip, speed 3.12,...)`.
- Yoshi animations and one rider: `run-clients.ps1 -Count 2 -Modes 6,6 -Lag 0,300 -Scripts '1:400:yoshi/1:540:mount/1:640:right40','1:520:mount' -Seconds 60`;
  player 2 logs `Yoshi ... is player 1's to ride: not getting on`, and shows the Yoshi running as in player 1's game.
- Yoshi egg: `run-clients.ps1 -Count 2 -Modes 7,6 -Scripts '1:100:to560_-600/1:300:egg','1:100:to600_-600' -Seconds 55`;
  both log `Yoshi FD00000000000001 here`, one game `... made again` if the colours came out different.
- A player dying (`-Scripts '','1:300:pit'`): it logs `the game stops actors (..); online they go on`, and the enemies on its screen keep walking during the death.
- High ping: `run-clients.ps1 -Lag 0,200` gives client 2 a simulated 200 ms ping (`lag=` in
  `NSMBW_ONLINE`: its packets held back half that each way). With both players given a Fire Flower and
  the first Goomba shot first (`-Scripts '1:60:power2/1:120:shoot/1:170:shoot/1:220:shoot/1:270:shoot/1:320:shoot/...'`),
  checked at 200 ms: carrying (either player lifting) and throwing, stomps and ground pounds both ways,
  item blocks (one item per player, the lagged one's grab removing it for the other), Yoshi licking,
  swallowing and spitting out the lagged player, and a Koopa shell the lagged player stomps and kicks
  (its states and the enemies it knocks out reach the other game).
- Two games in any place, each with its own options: `tools/duo.ps1`; Bowser's bridge: `tools/bridge.ps1`.
  More script steps: `midwayA.E` (the midway flag of area index A, entrance E, taken), `press` (ground-pounds the big switch that shows).
  More keys: `stomp=100000` (unhurt), `char=N`, `lag=N`, `trace=8` (clown cars), `trace=72` (the bridge), `onekey=1` (sprites in
  one place share a key again), `autopilot=11` / `14` (fly the clown car).
- Red coins by hand: `tools/redcoin-test.ps1` starts the server and two clients in mode 9 in 1-1 and
  glides both onto the bricks above the red ring (x 4760); play from there. Logs: `red ring ... gone through here: everyone's`,
  `player N went through the red ring ...: ours too`, `player N took red coin ... (N so far): ours too`, `red coin reward (...): this player's own`.

## Game fixes (not online)

- **Snowman Pokeys and ice balls** (`Fix_SanboHitIce`, 0x80A9D940): Newer's patch on the Pokey's
  `hitCallback_Ice` returns 0 for its snow ones (size nybble 2) with `mtlr r0; blr`, skipping the epilogue:
  the caller (`dEn_c::normal_collcheck`) went on with its stack 32 bytes off and crashed (the 5-3 title
  demo, an ice ball on the snowman). The same 0 is returned before the prologue.
- **Pokey segments' collision boxes** (`Fix_SanboPartsCreate`, 0x80A9F6F0): Newer's size patch scales the 4
  floats at segment +328, its `dCc_c` (vtable first): the vtable word is put back (harmless, never called).
- Testing: `NSMBW_TEST_DEMO=<n>` makes every title demo replay n (0: 5-3; the (world, level) table at
  0x802F49D0).

## Known limits

- 1-1's floor: thin seams and wobbling rectangles where the water's wave effect covers the sand
  appear in the base renderer too (seen with `offline=1`, nothing online running); the entity sync
  does not move scenery (`trace=1` shows only enemies being corrected).
- A test teleport a whole screen or more ahead can be pulled back toward the camera by the game's
  screen-edge rule (the camera follows slowly); the player still ends up far ahead of where it was.
- Moving platforms (profiles whose `dProf_getName` name has LIFT, SEESAW, BALANCE, SCALES, RAIL_POLY, ASHIBA,
  HURIKO, BURANKO, WATERWHEEL, OBJ_SPIN, SPIN_WIRE, WIRE_MOVE, WIRE_TURN, ELASTIC_KINOKO, MOVE_ON_GHOST,
  ROT_DOKAN, ROT_BARNAR; not `LINE_TRAIN`/`daLineTrain_c`, the Dry Bones coaster, nor `WM_*`) are shared like
  enemies: one game runs each, the others follow its position, x/y/z angles, speed and state (`kEntPlatform`:
  the entity's `anim`/`animRate` carry the x/z angles, `animFrame` its age). Most move by their own frame count,
  so each game's copy is as old as when it was made there: a copy younger than its runner's is run forward
  (its `execute`, vtable +0x20, up to 300 calls a frame) to the runner's age; a copy older than its runner's
  takes it over (the other game then runs its own forward). Other non-enemy sprites run in each game.
  Many platforms (`dPosGoAndComeExeFrm_c` lifts such as the 2-2 screw lifts, water waves, ...) are placed by
  the stage's frame count (`0x8042A200`, `dScStage_c`: +1 a frame, 0 as the course is made), which each game
  counts from when it came in: platform reports carry it (`animFrame`; `anim` is the age), and a game behind
  takes the higher count. Platforms use `dActorState_c`'s one-level state manager (`sStateMgr_c::changeState`
  `0x8001CC90`, `getStateID` `0x80040BC0`), read and set like enemies' (the 3-2 stretching mushrooms).
- **No bubbles:** every death is an ordinary one (a dead player sends `kPsDead`). The bubble feature was removed
  2026-12-31; its code and notes are in `..\..\bubble-feature-saved\`. Seven pass-through hooks stay at the addresses it
  hooked (the generated dispatch profile names them).
- **Eaten enemies:** an enemy on a Yoshi's tongue or in its mouth is its rider's game's; its state (`dEn_c::StateID_EatIn`,
  `_EatNow`) is sent, and `FollowEaten` puts every copy on the tongue of that Yoshi's copy (`setEatTongue` through the
  vtable), into the mouth (+876 = 2) and out again (`setEatTongueOff`, then the runner's state: a spat Koopa's shell slides).
- **Followed Monty Moles change state only as their runner does** (`sStateStateMgr_c::changeState` hook, profile 348
  only: holding a Cheep Cheep's turn hung the game, `sStateMethod_c::executeStateMethod` running its state again): a copy
  does not make its own moves (out of its pipe, turning: it judges by the players it sees here) except dying,
  being hit or frozen, our player's hits on it (which make it ours), bosses, blocks, and its first state.
- Auto-scrolling runs in each game (one who comes back in takes the others': below). Bosses: see "Added since Dec 27".
- **Back into an auto-scrolling course** (protocol 17): when another player's auto-scroll has run for 3 seconds or
  more, the stage is made at that player instead of the entrance (one on the ground first): `dScStage_c`'s place
  (0x80926110: area, zone, layer), `getPlayerSetPos`, `getPlayerCreateAction`. States carry the scroll (`dBg_c`
  +0x90000: settings +192..196, on +198, place +172, speed +184, point +236, loops +240, angles +248/+250); it is
  copied, and our player is kept on theirs until its entrance is over (`JoinFollow`). Until a second after, nobody can lift it
  (`kAutoPlacing`; a lift already on its way is answered with `kActFree`).
- **Used blocks** (protocol 19): `dObjBlockMng_c`'s list of used and broken blocks (set 0x800D0470, looked up as a
  block is made 0x800D0520) is one for everyone: `kEvBlockUsed`, kept by the server and replayed. One used stays used
  while the course is played (the game's own turns it back to a coin block when an area is loaded again). A block
  here that missed its hit gets the whole used look (`LookUsed`), a hidden one its own hit (0x80A76CC0). Items out in
  another game while we were elsewhere are made once near our screen (`MakeLateItem`).
- **One frame count for a stage** (protocol 18): spiked pillars (`LIFT_ZEN_TOGE`) and lifts that go back and forth
  (`dPosGoAndComeExeFrm_c`) take their place from the stage's frame count (0x8042A200) when made, then run alone. States
  carry the count; a stage is made with the highest count in its area (after 0x80925B40 puts it to 0), the game behind
  goes on to the one ahead, and movers placed by the count (0x800D7880) are placed again when it jumps (0x800D7820).
  Not those started by an event (0x800D7980, 0x800D79B0).

### Added since Dec 27 (protocol 21; the comments in `online_game.cpp` say more)

- **Bosses and enemies that take several hits** (`CounterOf`, `DamageTick`, `ApplyHits`): the count is one for everyone. A hit
  counts in the game that runs the enemy or whose player made it; another game's copy of it is undone. A boss just hit is safe from the
  other players for 90 frames. Beaten in one game, it is beaten in all by the game's own way (`BeatBosses`), so the course ends.
- **A boss's intro** (`IntroNow`, `IntroTick`): for one who comes in late it is run on, unseen, to where the others' is, or over.
- **Captain Bowser** (`ThrowTick`, `ThrowBroke`, `BowserReacts`): his rocks and fire come from the game that runs him.
- **Bowser's bridge, 8-24** (`IsBridgeSwitch`, `PressBridgeSwitch`, `BridgeTold`): each switch hurts him once, and that lets the next
  out. One pressed in any game is pressed in all by itself, and every game counts the hurt itself; only how much he has left is told,
  and a game that is behind for 240 frames is put level.
- **Clown cars** (`CarOf`, `PlaceOurCar`, `JoinByCar`, `SeeToCars`): one for each player, side by side as in couch co-op. Coming
  back in puts you in yours beside another player, for every level that has them (sprite 13). Only if the friend's own zone
  has them (`AreaHasCars`): the bridge and the cars are two zones of one area.
- **Coming back in with the midway flag taken** (`NotFromMidway`): `dInfo_c` +2804 is set to -1, or the game puts the player at
  the flag's saved place (+16/+20), off the auto-scroll's screen, and they die at once.
- **Keys of sprites in one place** (`KeyOfSprite`): the second and further of a kind at the same spot get the next free y.
- **Items** (`ItemsAhead`, `ItemHeldOff`): near an item that another player is near too, one game says whose it is, asked ahead.
- **Dropped enemies** (`ShareDrop`, `ApplyDrop`, `DropsElsewhere`): what spawners let out is shared; one game drops for those who
  see the same place.
- **Blocks** (`SeeToBlocks`): used and broken blocks are checked all the while, in what they are and how they look.
- **Donut blocks** (`DonutRiders`) and **corkscrews** (`ScrewRiders`, `ScrewPartRuns`): stand-ins count as riders.

### Added in protocol 10
- **8 players a room** (`kMaxPlayers` 8), all shown at once: a stand-in for each of the 7 others. The game
  has players 0-3 (`kPuppetSlots`); stand-ins 1-3 are players 1-3 and stand-ins 4-7 are made as players
  1-3 again (`PuppetNumber`). The game keeps one actor a number (`daPyMng_c` ids at 0x80354E10,
  `mPlayerType`): after making them, those are set back to stand-ins 1-3's, so the extras are only ours to
  pose. Stand-ins 1-3 are always made; 4-7 only for a player there is (one who joins later is seen from the
  next area or course). `AssignPuppets` maps stand-ins to server slots (those in our course first).
  Tested with 5, 6 and 8 clients on one server (`capture.ps1 -Count 8`): every game shows all the others.

### Added in protocol 9

- **Sounds:** each player state carries the player's 4 newest sound effects (`dAudio::SndObjctPly_c::startSound`
  on its own sound object) and a running count; the others play the new ones on its stand-in when it is on screen.
- **Solo courses:** switch palaces, music, Toad and challenge houses (shown 36-42 in `NewerRes/LevelInfo.bin`, and the disc's Toad house slots 26-32) are played alone; slots 40 and up (title screen, opening, ending) are never online. Played alone: no stand-ins,
  nothing shared. Every other level Newer lists (towers, castles... in slots past 1-9) is an online course.
- **Pause:** online, the pause menu stops nothing (`dGameCom::setGameStop` bit 1 is cleared): the course and
  this player go on; the player's buttons are cleared while it is open (`dAcPyKey_c::update`), so the menu's
  presses do not move it.
- **Loaded everywhere:** course sprites are made near every other player too (`MapActorScroolCreateCheck` again
  with the screen rectangle on them) and are not unloaded off the screen while others are in the course.
- **Blocks:** items let out by a sprite put into a state as in another game (a block hit there) are that game's:
  the copies here go. Two players hitting one block at once: the lower player's items stay.
- **Yoshi:** no pipe with something in its mouth; no carry-over Yoshis for stand-ins; one rider per Yoshi.
- **Escaping a hold:** the carrier lets go (`dAcPy_c::cancelCarry` with the held stand-in).
- **Less traffic** (protocol 21): a player's state goes in parts (`StateSender`, `StateMerge`): its core each frame it
  moves, the camera, sounds, clocks and auto-scroll when they change, all of it twice a second; players in other courses
  get whole states 5 times a second. Enemies, items and Yoshis are told of when the followers' reckoning (last place +
  speed, at most 12 frames) is more than 2 units off, on a change (three times over, for loss), and else every 10-60
  frames (`TellEntity`). Coins at their place are not sent. The console log has a `traffic:` line every 30 s.
  To go back: `sh snapshots/2026-12-27-before-traffic/restore.sh`.
