// Online play inside the game: see online_game.h. Everything here runs on the game thread (the
// hooks are the game's own functions, OnFrame its once-a-frame input read), so no locks are needed
// except inside OnlineClient. Addresses are NSMBW SMNE01 rev 1 (Newer runs on the same executable).
#include "online/online_game.h"

namespace OnlineWatchdog { void Tick(); }   // online_watchdog.cpp (testing: a stack when the frames stop)

#include "runtime_config.h"   // first: on Windows it brings windows.h, whose DrawText macro game_layout.h must see too
#include "abi_bridge.h"
#include "guest_interrupt_context.h"
#include "hle/gameplay_options.h"
#include "memory.h"
#include "netplay/game_layout.h"
#include "netplay/game_menus.h"
#include "online/online_client.h"
#include "runtime_log.h"

#include <SDL3/SDL.h>
#include <filesystem>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// The translated originals of the functions hooked below.
extern "C" void func_80046BB0(CpuContext* ctx);  // daPlBase_c::execute
extern "C" void func_80046AB0(CpuContext* ctx);  // daPlBase_c::preExecute
extern "C" void func_801450A0(CpuContext* ctx);  // dAcPy_c::postExecute
extern "C" void func_80145A60(CpuContext* ctx);  // dAcPy_c::draw
extern "C" void func_8008C6E0(CpuContext* ctx);  // dCc_c::checkCollision
extern "C" void func_80064D10(CpuContext* ctx);  // dActor_c::deleteActor
extern "C" void func_80064F50(CpuContext* ctx);  // dActor_c::ActorScrOutCheck
extern "C" void func_80162510(CpuContext* ctx);  // fBase_c::deleteRequest
extern "C" void func_80060460(CpuContext* ctx);
extern "C" void func_80060AB0(CpuContext* ctx);
extern "C" void func_8013AC50(CpuContext* ctx);  // dAcPy_c::setEatTongue(eater)
extern "C" void func_8013AC70(CpuContext* ctx);  // dAcPy_c::setEatTongueOff(eater)
extern "C" void func_8013AC90(CpuContext* ctx);  // dAcPy_c::setEatMouth(eater)
extern "C" void func_8013AD30(CpuContext* ctx);  // dAcPy_c::setEatSpitOut(eater)
extern "C" void func_8014EEF0(CpuContext* ctx);  // daYoshi_c: the player in its mouth struggles free
extern "C" void func_80047390(CpuContext* ctx);  // daPlBase_c::changeState(state, param)  // daPyMng_c::deleteCullingYoshi  // daPyMng_c::addRest(player, n, effect)
extern "C" void func_80068DE0(CpuContext* ctx);  // dActorCreateMng_c: create one course sprite
extern "C" void func_80077860(CpuContext* ctx);  // dBg_c::BgUnitChange
extern "C" void func_800883E0(CpuContext* ctx);  // dBlockMng_c: a background block hit (bounce / break)
extern "C" void func_8005EF50(CpuContext* ctx);  // daPyMng_c::createCourseInit
extern "C" void func_8008EF30(CpuContext* ctx);  // dCyuukan_c::setCyuukanData (midway point taken)
extern "C" void func_80050E60(CpuContext* ctx);  // daPlBase_c::setDemoGoal (flagpole)
extern "C" void func_80064610(CpuContext* ctx);  // dActor_c::construct
extern "C" void func_80022390(CpuContext* ctx);  // daEnBlockMain_c::playernumber_set (players - 1)
extern "C" void func_80141A60(CpuContext* ctx);  // dAcPy_c::ccCheckStamp(self cc, other cc): on another's head
extern "C" void func_80049C70(CpuContext* ctx);  // daPlBase_c::setPlayerJumpDai(other): stand on another
extern "C" void func_80053E60(CpuContext* ctx);  // daPlBase_c::setStampPlayerJump(bool, float): bounce off one
extern "C" void func_80053DF0(CpuContext* ctx);  // daPlBase_c::setStampReduction(): squashed by one on top
extern "C" void func_80054230(CpuContext* ctx);  // daPlBase_c::setHipAttackDamagePlayer(attacker): ground-pounded
extern "C" void func_801460F0(CpuContext* ctx);  // dAcPy_c::setDamage(actor, type)
extern "C" void func_801461D0(CpuContext* ctx);  // dAcPy_c::setForcedDamage(actor, type)
extern "C" void func_80056370(CpuContext* ctx);  // daPlBase_c::setBgPressReq(actor, type): crushed
extern "C" void func_80053940(CpuContext* ctx);  // daPlBase_c::setCcPlayerRev(cc, cc, float, int): side push

namespace OnlineGame {
void ReportKill(uint64_t key, const char* how, uint32_t actor);
bool OthersInCourse();
void ApplyHits(const OnlineProto::Event& e);
void ApplyThrow(const OnlineProto::Event& e);
void ThrowBroke(uint32_t rock);
void ApplyBroke(const OnlineProto::Event& e);
void MeteorShot(uint32_t meteor, uint32_t shot);
void ApplyMeteor(const OnlineProto::Event& e);
void ApplyIntro(const OnlineProto::Event& e);
bool BossInDefeat(uint32_t actor);
int BowserEnd(uint32_t actor, uint32_t state);
void ApplyPlayerAct(const OnlineProto::Event& e);
void ResetPuppetState(int puppet);
bool YoshiMouthFull(uint32_t yoshi);
void EatenMove();

namespace {

using namespace OnlineProto;

// ---- game addresses ----
constexpr uint32_t kNowScene = 0x80428732u;        // dScene_c::m_nowScene (u16)
constexpr uint32_t kStageGameMode = 0x8042A204u;    // dScStage_c::m_gameMode: 2 the title, 3 its demo replays
constexpr uint32_t kGameModeTitleReplay = 3;
constexpr uint32_t kStageInstance = 0x8042A1C8u;   // dScStage_c::m_instance: +0x120C world, course, area, zone
constexpr uint32_t kStartGameInfo = 0x80315B90u;   // dInfo_c::m_startGameInfo (+0xE world, +0xF course loaded)
constexpr uint32_t kInfoInstance = 0x80429F7Cu;    // dInfo_c::m_instance
constexpr uint32_t kBgInstance = 0x80429DD0u;      // dBg_c::m_bg_p
constexpr uint32_t kSwitchInstance = 0x8042A078u;  // dSwitchFlagMng_c::m_instance: u64 event flags at +0
constexpr uint32_t kBgParameter = 0x80429E00u;    // dBgParameter_c::ms_Instance_p: +0x38 screen left, top, width, height
constexpr uint32_t kPlayerType = 0x80354E60u;      // daPyMng_c::mPlayerType[4]
constexpr uint32_t kPlayerIds = 0x80354E10u;       // daPyMng_c's players by number (fBase ids; setPlayer/getPlayer)
constexpr uint32_t kPlayerEntry = 0x80354E50u;     // daPyMng_c::mPlayerEntry[4]: the slot plays
constexpr uint32_t kFnGetPlayer = 0x8005F900u;     // daPyMng_c::getPlayer(int)
constexpr uint32_t kFnConstruct = 0x80064610u;     // dActor_c::construct(profile, settings, pos*, ang*, layer)
constexpr uint32_t kFnGetMissSpinAngle = 0x80129910u;   // dAcPy_c::getMissSpinAngle: the twirl's turn now
constexpr uint32_t kFnDeleteActor = 0x80064D10u;   // dActor_c::deleteActor(u8 forever)
constexpr uint32_t kFnStartGame = 0x800BB780u;     // dInfo_c::startGame(const StartGameInfo_s&)
constexpr uint32_t kYoshiMdlFlags = 380, kYoshiMouthFull = 0x8;   // dYoshiMdl_c: bit 8 cheeks out (mouth full)
// dYoshiMdl_c +660: its mouth, 2 once something is in it (daYoshi_c::setEatActorMouthIn); calc2 grows the
// head joint's cheeks (+1016, eased) while it is 2.
constexpr uint32_t kYoshiMdlMouth = 660, kYoshiMouthIn = 2;
// daYoshi_c's eat state (its tongue: out, catching, back in) and the calls that start and run it.
constexpr uint32_t kYoshiEatStateNow = 0x150C;
constexpr uint32_t kYoshiStateAloneWait = 0x80376AC8u;   // daYoshi_c::StateID_AloneWait
constexpr uint32_t kYoshiStateEatNone = 0x80376E88u, kYoshiStateEat = 0x80376EC8u;   // daYoshi_c::StateID_EatNone, _Eat
constexpr uint32_t kFnYoshiChangeEatState = 0x8014ED00u, kFnYoshiExecuteEatState = 0x8014ECE0u;
constexpr uint32_t kStageFrames = 0x8042A200u;     // u32 the stage's frame count (dScStage_c: +1 a frame, 0 as the
                                                     // course is made): what dPosGoAndComeExeFrm_c lifts, water
                                                     // waves, ... go by (their place = this count, wrapped)
constexpr uint32_t kGameStop = 0x80429F48u;        // u32 dGameCom's game-stop bits (1: the pause menu)
constexpr uint32_t kPlayersInDemo = 0x80429CD8u;   // u32 (sda -22952): bit n, player n in a demo
constexpr uint32_t kFnSearchBaseById = 0x80162D00u;   // fManager_c::searchBaseByID(id)
constexpr uint32_t kStageTimerPtr = 0x8042A070u;   // dStageTimer_c* (sda -0x5610): +4 time << 12, +8 shown
constexpr uint32_t kFnCalcReductionScale = 0x800540F0u;   // daPlBase_c::calcReductionScale (squash, spring back)
constexpr uint32_t kFnMdlMngPlay = 0x800D6E90u;    // dPyMdlMng_c::play()
constexpr uint32_t kFnMdlSetFrame = 0x800D5C10u;   // dPyMdlBase_c::setFrame(float)
constexpr uint32_t kFnBanmGetFrame = 0x80168080u;  // m3d::banm_c::getFrame()
constexpr uint32_t kFnBanmGetRate = 0x801680C0u;   // m3d::banm_c::getRate()
constexpr uint32_t kFnCalcModel = 0x80145650u;     // dAcPy_c::calcModel()
constexpr uint32_t kFnStampReduction = 0x80053DF0u;   // daPlBase_c::setStampReduction()
constexpr uint32_t kFnInitStampReduction = 0x80053FE0u;   // daPlBase_c::initStampReduction(): only the squash
constexpr uint32_t kFnYoshiSetCcData = 0x80151D00u;   // daYoshi_c::setCcData()
constexpr uint32_t kFnHipAttackDamagePlayer = 0x80054230u;   // daPlBase_c::setHipAttackDamagePlayer(attacker)
// The star coins of the course being played: who took each (0-3), 4 = not taken (dGameDisplay_c::setCollect
// shows them from here; a cleared course writes them into the save).
constexpr uint32_t kCollectionCoin = 0x803741B0u;   // u32[3]
constexpr uint32_t kCoinNotTaken = 4;
constexpr uint32_t kFnPyDamage = 0x801460F0u;      // dAcPy_c::setDamage(actor, type): what a ground pound does to one
constexpr uint32_t kFnVsPlHipEffect = 0x80048C40u; // daPlBase_c::setVsPlHipAttackEffect(): the pounder's effect
constexpr uint32_t kDamageVsPlHip = 5;             // the damage type a player's ground pound gives another
constexpr uint16_t kSceneWorldMap = 0x003, kSceneStage = 0x005, kSceneCourseIn = 0x007;
constexpr uint16_t kProfilePlayer = 13;
constexpr uint16_t kProfileYoshi = 14;             // daYoshi_c
constexpr uint32_t kCaptainBowserVt = 0x80E60020u; // daCaptainBowser (Bowser's Keep), hurt only by the clown cars' shots
constexpr uint32_t kProfileBowserRock = 671, kProfileBowserFire = 654;   // what he throws (daKoopaThrow; its kind and speed at random)
constexpr uint32_t kBowserBrokeTag = 0xB0580000u;  // the same: one of them broke on a player (c: who threw it, a's low 24 bits: its number)
constexpr uint32_t kBowserThrowTag = 0xB0570000u;  // kEvShot's b: he threw something (low 16 bits: its profile)
constexpr uint32_t kMeteorTag = 0x3E7E0000u;       // kEvShot's b: a meteor of Bowser's Keep shot by a player (see MeteorShot)
constexpr uint16_t kProfileMeteor = 508;            // Newer's (sprite 183): bursts when shot, some with a bubble or coins
constexpr uint16_t kProfileShownShot = 658;         // what another player's, shown here, goes by: what it meets asks for 657 and lets it be
constexpr uint16_t kProfileCarShot = 657;          // the bullet a clown car fires (Newer's, in the car's 0x80E31188)
constexpr uint16_t kProfileFireBall = 105;         // a player's fireball (dAcPy_c::createFireBall)
constexpr uint16_t kProfileYoshiEgg = 330;         // a Yoshi egg out of a block (daEnBlockMain_c::yossy_set / eggitem_set)
constexpr uint32_t kFireBallCaller = 0x8013BD24u;  // the construct in dAcPy_c::createFireBall
// The ice flower's and the penguin suit's ice ball: the same function's other construct, profile 104.
constexpr uint16_t kProfileIceBall = 104;
constexpr uint32_t kIceBallCaller = 0x8013BDA4u;
// Newer's hammer suit: its throw (in its patch of createFireBall) makes profile 115 (the Hammer Bros'
// hammer) with no settings, then gives it its thrower: +1104 the player's id, +1112 its number + 256,
// its scale (+220, the float at 0x80E54BFC), and starts it through its vtable's +140 (r4 the player).
constexpr uint16_t kProfileHammer = 115;
constexpr uint16_t kProfileMontyMole = 348;          // daEnChoropu_c
constexpr uint16_t kProfileRevivalBubble = 221;     // daEnHatenaBalloon_c (dEnemyMng_c::createRevivalBallon)
constexpr uint32_t kFnSimpleChangeScene = 0x800D0030u;     // dNext_c::simpleChangeScene(file, nextGoto, fader)
constexpr uint32_t kNextInstance = 0x80429FC0u;     // dNext_c* (sda -22208)
constexpr uint32_t kCdInstance = 0x80429E98u;       // dCd_c* (sda -22504): its areas' files, 944 bytes each
constexpr uint32_t kFaderCircle = 5;                // dFader_c's circle wipe (pipes, doors)
constexpr uint32_t kPlayersInGame = 0x80429CA0u;    // u32 daPyMng_c's count of players in the game (sda -23008)
constexpr uint32_t kPlayersAlive = 0x80429CA8u;     // u8 daPyMng_c: bit n, player n counted in it (sda -23000)
constexpr uint32_t kPlayerRest = 0x80354E90u;       // daPyMng_c::mRest[type]: lives
constexpr uint32_t kActCenter = 208;               // dActor_c: mVec2_c its centre from its place
constexpr uint32_t kPyNumber = 909;                 // dAcPy_c: u8 its player number
constexpr uint32_t kPyScrollPos = 5420;             // dAcPy_c: mVec3_c the camera's point on it
constexpr uint32_t kHammerCaller = 0x80DFAE5Cu, kHammerScale = 0x80E54BFCu;
// dEn_c's dIceMng_c (+1156): the ice blocks it froze the enemy in, at +52 (12 of them, daIce_c, profile 411).
constexpr uint32_t kEnIceMng = 1156, kIceMngActors = 52;
constexpr uint16_t kProfileIce = 411;
constexpr uint16_t kSpriteRedCoin = 144, kSpriteRedRing = 156;
constexpr uint16_t kSpriteStarCoin = 32;   // EN_STAR_COIN
constexpr uint16_t kProfileRedCoin = 409, kProfileRedRing = 495;
constexpr uint64_t kYoshiKeyTag = 0xFDull << 56;  // a Yoshi's key: the egg's, or the game that had it first's
// Enemy states: dActorMultiState_c's sStateStateMgr_c at +0x394. Its state IDs are static objects, the
// same address in every game, so one game's state can be set in another's copy.
constexpr uint32_t kActStateMgr = 0x394;
constexpr uint32_t kFnStateMgrChange = 0x800675D0u;   // sStateStateMgr_c::changeState (its vtable +24: the check)
constexpr uint32_t kFnStateMgrGetID = 0x80020FF0u;    // sStateStateMgr_c::getStateID
constexpr uint32_t kFnPlainStateMgrChange = 0x8001CC90u;  // sStateMgr_c<dActorState_c,...>::changeState (platforms...)
constexpr uint32_t kFnPlainStateMgrGetID = 0x80040BC0u;   // its getStateID
constexpr uint32_t kFnActorChangeState = 0x800675C0u; // dActorMultiState_c::changeState(const sStateIDIf_c&)
constexpr uint32_t kFnGetRideYoshi = 0x80139950u;     // dAcPy_c::getRideYoshi
constexpr uint32_t kFnDeleteCullingYoshi = 0x80060AB0u;
constexpr uint32_t kFnEatTongue = 0x8013AC50u, kFnEatTongueOff = 0x8013AC70u, kFnEatMouth = 0x8013AC90u,
                   kFnEatSpitOut = 0x8013AD30u, kFnEatMove = 0x8013B180u;
constexpr uint32_t kFnPlChangeState = 0x80047390u;
enum : uint32_t { kActEatTongue = 1, kActEatTongueOff = 2, kActEatMouth = 3, kActEatSpitOut = 4, kActState = 5,
                         kActLift = 6, kActRelease = 7, kActFree = 8, /* 9: was popping a bubble */ kActLetOut = 10, kActCarBump = 11 };
constexpr uint32_t kThrowSpeedY = 0x80325340 + 68;   // dAcPy_c::setThrowActor's upward speed
constexpr uint32_t kPyStateNow = 0x1490;     // daPlBase_c: the state it is in (its state manager's; +0x1494 is not it)
constexpr uint32_t kStDucksHeld = 71;         // holds a player up under a low ceiling: that one ducks (0x801432F0)
constexpr uint32_t kPyStatus = 0x1014;       // daPlBase_c: status bit words (isStatus)
constexpr uint32_t kActThrownBy = 0x3A8;     // dActor_c: who threw it, and frames it ignores them (+4)
constexpr uint32_t kActEatenBy = 872, kActEatStage = 876;   // dActor_c: its eater's id; 1 tongue, 2 mouth
constexpr uint32_t kYoshiEating = 5408;
constexpr uint32_t kFnYoshiStruggle = 0x8014EEF0u;   // daYoshi_c, player: spits it out, if it has it (1)
constexpr uint32_t kFnYoshiSpitOut = 0x8014EFB0u;    // daYoshi_c::setDamageSpitOut(bool)
constexpr uint32_t kYoshiMdlMng = 5332, kYoshiMdl = 5336;   // daYoshi_c: its dPyMdlMng_c, and the model in it
constexpr uint32_t kYoshiCcTargets = 376;   // daYoshi_c's contact box: the kinds it touches (bit 2: Yoshis)
constexpr uint32_t kYoshiRider = 5412;   // daYoshi_c: its rider's id (0: nobody on it)
constexpr uint32_t kRideYoshiBit = 1u << 11;   // status 75, in the word at kPyStatus + 8
constexpr uint32_t kFnYoshiRideOff = 0x8014EB80;   // daYoshi_c::setRideOffPlayer   // daYoshi_c: the id of what it has on its tongue / in its mouth
constexpr uint32_t kFnLiftUpOffset = 0x8012DE20;   // dAcPy_c::getLiftUpOffset: how high it holds a player
constexpr uint32_t kFnReleaseCarryActor = 0x8012E5A0;   // dAcPy_c::releaseCarryActor(): lets it drop, as when hit
constexpr uint32_t kFnReleaseCarry = 0x8012E510;   // dAcPy_c: lets go of what it carries
constexpr uint32_t kFnSpinLiftUpActor = 0x8012F270;   // dAcPy_c::setSpinLiftUpActor(lifter)
constexpr uint32_t kPyLiftUp = 10204;   // dAcPy_c: how far up its lift is, 0-1 (getLiftUpOffset's factor)
constexpr uint32_t kPyCarriedBy = 4104, kPyCarrying = 10872;   // the lifter's id; the lifted one's
constexpr uint16_t kProfileCoinJump = 403, kProfileBlockOneUp = 385, kProfileBlockCoin = 386;
constexpr uint32_t kBlockHitTag = 0xB10C0000u;
constexpr uint32_t kHipQuakeTag = 0x41B00000u;
constexpr uint32_t kFnCvtSndPos = 0x8006A4B0u;   // dAudio::cvtSndObjctPos(place): where on the screen
constexpr int32_t kSdaSndEmy = -22820, kSdaSndMap = -22816;   // (r13) the sound objects for sounds at a place
constexpr uint32_t kSndObjPos = 164;             // NMSndObject: where on the screen it is
constexpr uint32_t kClockTag = 0xC10C0000u;      // kEvShot's b: a game's count of the stage's frames, c (see ClockTick)
constexpr uint32_t kGoneOffTag = 0x60FF0000u;    // kEvShot's b: enemies that went off, not beaten (see NoteGoneOff)
constexpr uint32_t kBossHitTag = 0xB0550000u;    // kEvShot's b: an enemy that takes several hits: how hurt it is (see DamageTick)
constexpr uint32_t kIntroTag = 0xB1570000u;      // kEvShot's b: how far a boss's intro is in a player's game (see IntroTell)
constexpr uint32_t kDonutTag = 0xD0490000u;      // kEvShot's b: a donut block set off (see Online_DonutSet)
constexpr uint32_t kItemAskTag = 0x17E40000u;    // kEvShot's b: who gets an item (see ItemHeldOff); low byte 0 asked, 1 given
constexpr uint32_t kStepTag = 0x57E90000u;       // kEvShot's b: a player steps on or off a platform (see TellStep)
constexpr uint32_t kSoundTag = 0x50D00000u;      // kEvShot's b: the course's sounds (see WorldSound)
constexpr uint32_t kPSwitchTag = 0x95300000u;    // kEvShot's b: a P switch pressed (low byte: its kind), c its time   // kEvShot's b: a player's ground pound landed (low byte: its type)   // kEvShot's b: a block hit (see ApplyBlockHit)
constexpr uint32_t kTileByBlockHit = 0x10000u;   // kEvTile's c: changed by a block hit (its bounce)
constexpr uint16_t kProfileItem = 60;              // EN_ITEM: mushroom, flowers, star, 1-up... out of blocks
constexpr uint8_t kKindEnemy = 3;                  // dActor_c kind of enemies (and things that act like them)
// Enemy-kind actors each game keeps to itself: the flagpole (daEnGlpole_c, its flag and the course
// clear are each player's own: one player's goal leaves it up for the others).
constexpr uint16_t kProfileGoalPole = 151;
constexpr uint32_t kSceneWord = 0x80428730u;       // dScene_c: next scene << 16 | now scene
constexpr uint32_t kSceneStopNext = 0x8042F680u - 22920u, kSceneStopNow = 0x8042F680u - 22918u;
constexpr uint32_t kFnDeleteRequest = 0x80162510u; // fBase_c::deleteRequest()
constexpr uint16_t kProfileOpeningTitle = 0x2BB;

// actor fields
constexpr uint32_t kActProfile = 0x08;     // fBase_c profile (u16)
constexpr uint32_t kActPos = 0xAC;         // mVec3_c
constexpr uint32_t kActSpeed = 0xE8;       // mVec3_c
constexpr uint32_t kActAngle = 0x100;      // mAng3_c (3 x s16)
constexpr uint32_t kActDirection = 0x348;  // u8: 0 right, 1 left
constexpr uint32_t kActArea = 0x349;       // u8: the zone it is in
constexpr uint32_t kActSpawnFlag = 0x34C;  // u8*: its course sprite's flags (bit 0 out, bit 3 gone)
constexpr uint32_t kActKind = 0x38C;       // u8: dActor_c kind
constexpr uint32_t kActLayer = 0x38D;
// enemy (dEn_c) fields: dEn_c::setDeathInfo_* (stomped, fire, shell, ...) asks for a death (+0x432);
// dEn_c::preExecute then marks it dead (+0x390, for good) and goes to the death state (+0x424), which
// plays out (squashed, falling off the screen) until the actor goes.
constexpr uint32_t kEnDeathState = 0x424;  // sStateID* of the death state
constexpr uint32_t kEnDead = 0x390;        // u8: dead
// dEn_c's death info (what dEn_c::setDeathInfo_* fill in): +1044/+1048 its speed, +1052/+1056 its fall,
// +1060 the death state (sStateID*), +1064/+1068, +1072 the direction, +1073 the player who did it,
// +1074 a death asked for (dEn_c::preExecute then starts it).
constexpr uint32_t kEnDeathInfo = 1044;
constexpr uint32_t kEnDeathAsked = 1074;
constexpr uint32_t kDeathBombTag = 0xB0B00000u;  // kEvKill's d: a Bob-omb that went off
constexpr uint32_t kDeathStateTag = 0x5D000001u;      // died in a state of its own (IsDieState), told with it
constexpr uint32_t kDeathTag = 0xDE000000u;   // kEvKill's d: how it died is in c, e-j
// player fields
constexpr uint32_t kPyPowerup = 0x1090;    // PLAYER_POWERUP now (+0x14E0: the one it is changing to)
constexpr uint32_t kPyVtSetPowerup = 228;  // vtable: set the power-up at once (model, size): 0x801467B0
constexpr uint32_t kPyBodyCc = 0x148;      // dCc_c: the body (what touches players and enemies)
constexpr uint32_t kCcEntered = 0xA2;      // u8 (dCc_c): in the collision list
constexpr uint32_t kCcAttack = 0x2D;       // u8 (dCc_c): attack kind (7: ground pound)
constexpr uint32_t kPyAttackCc = 0x12AC;   // dCc_c: the player's attack (setCcAtHipAttack: kind 7)
constexpr uint8_t kAttackHipAttack = 7;
constexpr uint32_t kFnCcEntry = 0x8008C330u;   // dCc_c::entry() (only if not in it yet)
constexpr uint32_t kPyMdlMng = 0x2A60;     // dPyMdlMng_c
constexpr uint32_t kPyMdl = 0x2A64;        // dPyMdlBase_c* (in the manager)
// model fields
constexpr uint32_t kMdlAnm = 0x154;        // current body animation id
constexpr uint32_t kMdlBanm = 40;          // m3d::anmChr_c of the body
constexpr uint32_t kMdlVtSetAnm = 92;
constexpr uint32_t kMdlBodyAnm = 0x158;    // the upper body's own animation (carrying), when it differs
constexpr uint32_t kMdlBodyBanm = 96;      // m3d::anmChr_c of the upper body
constexpr uint32_t kFnSetBodyAnm = 0x800D6200u;     // dPyMdlBase_c::setBodyAnm(id, rate, frame, blend)
constexpr uint32_t kFnCopyLinkAnm = 0x800D6940u;    // dPyMdlBase_c::copyLinkAnm(blend): its animation onto the linked model's upper body
constexpr uint32_t kMdlLink = 36;          // the model of the player it holds up (dAcPy_c::setSpinLiftUpReserve)
constexpr uint32_t kMdlFlags = 380, kMdlOwnArms = 0x80;   // held up: ducking or throwing, the upper body its own
constexpr uint32_t kFnReleaseBodyAnm = 0x800D62F0u; // dPyMdlBase_c::releaseBodyAnm(blend)
constexpr uint32_t kFnSetBodyFrame = 0x800D5C80u;   // dPyMdlBase_c::setBodyFrame(frame)
constexpr uint32_t kMdlRideAnm = 0x15C;    // the ride animation (on a Yoshi) playing, when kMdlAnm is -1
constexpr uint16_t kAnimRide = 0x8000;     // sent anim: a ride animation (setRideAnm), not setAnm's
constexpr uint32_t kFnSetRideAnm = 0x800D65E0u;   // dPyMdlBase_c::setRideAnm(id, rate, blend, frame)      // vtable: setAnm(id, rate, blend, frame)

constexpr uint32_t kWpadLeft = 0x0001, kWpadRight = 0x0002, kWpadDown = 0x0004, kWpadUp = 0x0008;
constexpr uint32_t kWpadTwo = 0x0100, kWpadOne = 0x0200;
// Held sideways: screen directions.
constexpr uint32_t kScrRight = kWpadDown, kScrLeft = kWpadUp;

constexpr double kFrameMs = 1000.0 / 60.0;

bool g_debug = false;
#define OLOG(...) RT_LOGF(RT_TAG_RUNTIME, __VA_ARGS__)
#define ODBG(...) do { if (g_debug) RT_LOGF(RT_TAG_RUNTIME, __VA_ARGS__); } while (0)

bool InRam(uint32_t a) { return a >= 0x80000000u && a < 0x81800000u; }
// Course data (sprite lists) is in MEM2.
bool InMem(uint32_t a) { return InRam(a) || (a >= 0x90000000u && a < 0x94000000u); }
float RdF(uint32_t a) { return Memory::ReadFloat32(a); }
float RdFBits(uint32_t bits) { float f; std::memcpy(&f, &bits, 4); return f; }

// A call into the game, as the game would make it: on a private copy of this thread's registers,
// with scratch room on the guest stack for arguments passed by pointer.
struct GuestCall {
    GuestInterruptCallbackContext g;
    CpuContext* c;
    GuestCall() : c(g.get()) { c->gpr[1] -= 256; }
    uint32_t Scratch(uint32_t offset) const { return c->gpr[1] + 64 + offset; }
    uint32_t Run(uint32_t fn) { InvokeIndirectCpu(fn, c); return c->gpr[3]; }
};

uint32_t GetPlayer(int i) {
    GuestCall call;
    call.c->gpr[3] = static_cast<uint32_t>(i);
    const uint32_t p = call.Run(kFnGetPlayer);
    return InRam(p) ? p : 0;
}

// m3d::banm_c::getFrame/getRate go through the animation object (+4) and its vtable (+32/+44): only
// called when both are real (a model between animations, as just off a Yoshi, can hold a stale one).
bool BanmOk(uint32_t banm) {
    if (!InRam(banm)) return false;
    const uint32_t obj = Memory::Read32(banm + 4);
    if (!InRam(obj)) return false;
    const uint32_t vt = Memory::Read32(obj);
    if (vt < 0x80000000u || vt >= 0x81800000u) return false;
    const uint32_t f1 = Memory::Read32(vt + 32), f2 = Memory::Read32(vt + 44);
    return f1 >= 0x80000000u && f1 < 0x81800000u && f2 >= 0x80000000u && f2 < 0x81800000u;
}

uint16_t Profile(uint32_t actor) {
    return InRam(actor) ? Memory::Read16(actor + kActProfile) : 0;
}

// ---- state ----
constexpr uint32_t kPyCharacter = 5332;                   // daPlBase_c: who it is (PLAYER_TYPE)
constexpr uint32_t kProfileCar = 299, kCarRider = 1848;   // daJrClownForPlayer_c, and who sits in it
uint32_t OurCarSeat();
uint32_t CarOf(int index);
struct Puppet {
    bool dead = false;          // its player is dying there: no enemy goes for it
    uint32_t actor = 0;    // the dAcPy_c of local slot 1-3
    bool shown = false;
    uint16_t lastAnim = 0xFFFF;
    bool lifting = false;
    bool placing = false;  // being put where another player is (kAutoPlacing)
    bool ground = false;     // standing on the ground there
    bool riding = false;     // on a Yoshi in its game (not to be lifted off it)    // its player's upper body is in a carry animation there (lifting / holding someone)
    uint8_t lastPowerup = 0xFF;
    uint8_t character = 0;   // the model it was made with (PLAYER_TYPE)
    uint32_t goneId = 0, goneAt = 0;   // its last actor, on its way out: made again as who its player is now (RemakePuppets)
    int remakes = 0;
    // Thrown by us: on its way as thrown here until its own game (still holding it there) catches up, then
    // eased onto where that game has it.
    int thrownFrames = 0;
    float simPos[2] = {}, simSpeed[2] = {}, groundY = 0.0f;
    float ease[2] = {};
    uint32_t idleState = 0;  // its state as made (+0x1494) and status words (+0x1014..): put back after a throw
    uint32_t idleStatus[6] = {};
    float lastSetX = 0.0f, lastSetY = 0.0f;   // where PosePuppet last put it (testing)
    bool soundsKnown = false;  // its player's sound count seen (sounds before that are not played)
    uint16_t soundCount = 0;   // its player's sounds played here so far
    int headOf = -1;           // held up by another of the others: on that stand-in's head
    // Held up: the holder's animation on its upper body, as last put there (HeldArms).
    struct Arms { uint32_t main = 0xFFFFFFFFu, body = 0xFFFFFFFFu, holder = 0xFFFFFFFFu; } arms;
    int letGoBy = -1;          // the slot that held it, by its own word no more (that one's may come later)
};

struct Game {
    bool active = false;
    uint32_t seq = 0;
    bool inCourse = false;
    uint32_t typesBefore[4] = {};      // mPlayerType as the course began, before the stand-ins' characters
    bool typesKept = false;
    uint16_t course = kNoCourse;
    uint8_t area = 0;
    uint32_t courseFrames = 0;   // frames since this area was loaded
    uint32_t entryFrames = 0;    // frames since this time into the course (test scripts: across areas)
    bool viaCourseIn = false;    // the stage was entered the normal way (course-in screen), not a cutscene
    Puppet puppets[kMaxPlayers];  // stand-ins 1-7, one for each other player (see CreatePuppets)
    // Which player (server slot) each stand-in is: up to 8 in a room, the game has 3 stand-ins; those
    // in our course first (see AssignPuppets).
    int puppetServer[kMaxPlayers] = {-1, -1, -1, -1, -1, -1, -1, -1};
    int assignLogs = 0;
    int localSlot = -1;          // our slot on the server
    uint32_t localPlayer = 0;    // player 1's dAcPy_c this frame

    // the world of the course we are in
    std::unordered_set<uint64_t> killed;                 // sprite keys gone for good
    std::unordered_map<uint32_t, uint64_t> flagToKey;    // spawn flag byte -> its sprite key (this area)
    std::unordered_map<uint32_t, uint64_t> sameSpot;     // sprites in the place of another of their kind -> their key (KeyOfSprite)
    uint32_t sameSpotOf = 0;                             // the area's file that is for
    bool oneKey = false;                                 // testing: not told apart, as before
    std::unordered_map<uint32_t, uint32_t> flagToActor;  // spawn flag byte -> the actor made from it
    std::map<uint64_t, Event> tiles;                     // tile changes in this course (any area), by place
    bool applyingRemote = false;
    int scrollOutDepth = 0;      // inside ActorScrOutCheck
    int deleteActorDepth = 0;    // inside dActor_c::deleteActor
    bool tearingDown = false;    // the stage scene is going away (death, exit): its actors with it
    bool cleared = false;                                // sent our clear of this course
    std::unordered_map<uint32_t, uint32_t> flags;        // area << 8 | event -> on, as the room last set it
    uint64_t momentary = 0;                              // those on only while a player is somewhere (RunIfSwitch)
    uint32_t ifSwitchLogs = 0;
    uint64_t lastFlags = 0;                              // this area's event flags last frame
    bool haveMidway = false;                             // the midway point of this course is ours

    // lobby
    bool ready = false;
    uint16_t proposal = kNoCourse;
    uint16_t pendingStart = kNoCourse;
    uint32_t startTries = 0;

    // autopilot (testing)
    int autopilot = 0;
    struct ScriptStep { uint32_t entry, frame; std::string action; };
    std::vector<ScriptStep> script;   // NSMBW_ONLINE script=entry:frame:action/... (goto, pit, fire)
    uint32_t entries = 0;             // times in a course from the map
    uint32_t sentDeaths = 0;
    float glidePos[2] = {};
    std::vector<std::pair<float, float>> glidePath;
    uint32_t glideHold = 0, glideHoldFor = 0;
    bool gliding = false;
    uint32_t lastStepFrame = 0;
    uint32_t holdButtons = 0, holdFrom = 0, holdUntil = 0;   // test script: buttons held (g.seq range)
    std::unordered_set<uint64_t> seenDead;   // testing: enemies seen dying here (logged once)
    bool noDeathCheck = false;
    bool offline = false;             // testing: autopilot into the course, nothing online in it
    uint16_t traceProfile = 0;
    // Testing (tour=1): every course in turn, the player flown (levitating) to its flagpole.
    bool tour = false;
    // Testing (arena=N, tools/entity-arena.py's levels): N of them in turn, both players from box to box.
    int arena = 0, arenaBoxes = 10, arenaSaved = 0, arenaSet = 0;  bool arenaRide = false, arenaBack = false, arenaStand = false;   // stand=1: put on the very spot, and left there
    std::vector<std::pair<float, float>> arenaSpots;   // spots=X,Y/X,Y/...: a real level, from place to place in it
    int testChar = -1;  // testing (char=N): our character
    int meteorKind = 0; // testing (meteor=N): what is in every meteor (1 an item bubble, 2 coins)
    int startPower = -1;  // testing (pow=N): our power-up as the course starts
    int bossLife = 0;   // testing (life=N): Captain Bowser starts with this much, in every game
    int stomp = 0;   // testing (stomp=N): in a real boss room, the players on the boss's head by turns, every N frames
    uint16_t arenaCourse = 0xFFFF;
    uint16_t tourCourse = 0xFFFF;   // the course flown now (or last)
    uint32_t tourStart = 0, tourStep = 0, tourStuck = 0;
    float tourLastX = 0.0f;
    bool tourPit = false;
    // Testing: coop=1 makes this game a couch co-op one (the game's own player 2, Luigi, on remote 2,
    // driven by the test script's p2* actions): how the game itself does carrying, Yoshi, ...
    bool coop = false;
    int startArea = 0, startEntrance = 0;   // testing: area=N;entrance=M (the course started there)
    bool roomStart = false;                 // the room has just started the course: everyone from its start (Online_StageSetPlace)
    uint32_t startTriedAt = 0;              // g.seq of our last try at starting it
    int headLogs = 0;
    int rideMissLogs = 0;
    int bodyAnmLogs = 0;
    int liftRefuseLogs = 0;
    uint32_t liftRefuseAt = 0;
    int decRestLogs = 0;
    int demoMaskLogs = 0;
    // Course sprites put into a state as in another player's game (a block hit there bouncing here): what
    // they let out (items out of the block) is that game's, sent from there; their own copies here go.
    std::unordered_map<uint32_t, uint32_t> remoteDrivenAt;   // an actor's own number (its first word) -> g.seq. (Not by its
                                                             // place in memory: the next block bounced there, and ours gave nothing)
    int eatBlockLogs = 0, landYoshiLogs = 0;
    // Debug: a stand-in's words before a Yoshi ate it, logged against them a second after the spit.
    std::vector<uint32_t> eatSnap;
    int eatDiffPuppet = 0;
    uint32_t resetPuppets = 0;
    std::unordered_map<uint32_t, uint8_t> yoshiTongue;
    std::unordered_map<uint32_t, uint32_t> yoshiTongueAt;   // a Yoshi copy: its rider's game had its tongue out
    std::vector<uint32_t> tongueSnap;   // debug: our Yoshi (and its model) at rest, against its tongue out
    uint32_t tongueDiffAt = 0, tongueOwnAt = 0;   // bit n: puppet n back to waiting next frame (out of a state change of the game's)
    uint32_t eatDiffAt = 0;
    int blockHitDepth = 0;                 // inside this game's own block hit (its tile changes are its bounce's)
    bool replayingBlock = false;           // another player's block hit played here
    struct ReplayedHit { float x, y; uint32_t seq; };
    std::vector<ReplayedHit> replayedHits; // where other players' block hits were played here lately
    // Blocks bouncing here (kProfileBounce, which puts the tile back as it ends): of our own hits, and of
    // other players' hits played here. By tile (TileKey). Over as it puts the tile back (Online_BgUnitChange):
    // its memory looks the same after it is gone, id and all. (Gone without: over after kBounceFrames.)
    struct Bounce { uint32_t actor, id, seq; };
    std::unordered_map<uint32_t, Bounce> ownBounces, playedBounces;
    std::unordered_map<uint32_t, Event> heldTiles;   // others' tiles where our own block still bounces
    uint32_t hitTile = 0;                  // the tile of the block hit going on
    // The block our player ground-pounded and may still sit on, Down held (SitOnCoinBrick).
    struct Sit {
        bool on = false;
        uint8_t hit[16] = {};              // the hit, as the game gave it to the block manager
        uint32_t tile = 0, now = 0;        // the block's tile (TileKey) and what it was last set to
        int off = 0, hits = 0;             // frames not on it; hits so far
        float lastY = 0;
    } sit;
    int bounceLogs = 0;
    int echoItemLogs = 0;
    int pipeRefuseLogs = 0;
    uint16_t soloLogged = 0xFFFF;
    bool pausedOnline = false;
    // This player's sound effects (dAudio::SndObjctPly_c::startSound on its own sound object, at
    // sndOffset in the player): sent with its state, played by the others on its stand-in when in view.
    uint32_t sndOffset = 0;
    uint16_t soundCount = 0;
    uint16_t sounds[kStateSounds] = {};
    int16_t soundArgs[kStateSounds] = {};
    uint8_t soundHasArg = 0;
    // Enemies that went away without being beaten (kicked off, fallen, ...) while someone is still where they
    // come from: not made again until nobody is (NoteGoneOff). Sprite key -> when.
    std::unordered_map<uint64_t, uint32_t> goneOff;
    int goneOffLogs = 0;
    int popLogs = 0, peerMadeLogs = 0, doorLogs = 0;
    uint32_t doorWait = 0;      // frames our player has stood waiting in a shut door (DoorTick)
    // The other players' screens as their games have them (left, top, width, height; by puppet), and what of the
    // course they last covered here, in 16-pixel steps (Online_SpriteScrollCreate).
    struct PeerScreen { bool on = false; float left = 0, top = 0, width = 0, height = 0; };
    PeerScreen peerScreen[kMaxPlayers];
    // Enemies off every screen (see Online_ActorScrOutCheck): when each went, and those another game still has
    // on our screen that are not here: made where they are (Online_SpriteScrollCreate).
    std::unordered_map<uint64_t, double> wentAt;
    struct Wanted { float x = 0, y = 0; int slot = 0; };
    std::unordered_map<uint64_t, Wanted> wanted;
    struct Cannon { uint32_t first, frames; };
    std::unordered_map<uint32_t, Cannon> cannons;      // by id: how far into its round it was made; the clock last (CannonByClock)
    std::unordered_map<uint32_t, uint32_t> stretchParents;      // by id: the actor (StretchByClock)
    std::unordered_map<uint32_t, uint32_t> belts, beltRounds;   // spikes on belts: the clock last; how long a round is (BeltByClock)
    std::unordered_map<uint64_t, uint32_t> runnerQuiet;   // nothing has come from its runner since (OwnEnemy)
    struct DropWait { uint32_t since = 0, last = 0, seen[OnlineProto::kMaxPlayers] = {}; };
    DropWait dropWait[16];                             // the same, of the other spawners (kDropKinds)
    uint32_t dropNumber = 0;                           // the last enemy our spawners dropped (DropKey)
    std::unordered_set<uint64_t> ownShots;             // cannon shots our own cannons made (CannonShotKey)
    struct RockWaiting { uint32_t actor, id, seq; uint16_t tag = 0; };   // a Spike's ball made here, its runner's key not here yet
    struct RockKey { uint64_t key; int slot; float x, y; uint32_t seq; uint16_t profile; OnlineProto::Event ev = {}; uint16_t tag = 0; };   // its runner's key, our Spike's ball not made yet
    struct MadeShot { uint64_t key; uint32_t seq; uint16_t profile; uint16_t tag = 0; };   // a shot made here from its runner's word (ThrownTick)
    std::vector<MadeShot> madeShots;
    int thrownLogs = 0;
    std::vector<RockWaiting> rocksWaiting;
    std::vector<RockKey> rockKeys;
    std::vector<RockKey> ownRocks;                     // those we told of as ours (two games may both have thought so)
    int rockLogs = 0;
    uint32_t pushingState = 0;                         // the actor being put into its runner's state right now (PushState)
    uint32_t dropLast[OnlineProto::kMaxPlayers] = {};  // each player's newest one we heard of, and when
    uint32_t dropSeen[OnlineProto::kMaxPlayers] = {};
    uint32_t dropHeldSince = 0, dropHeldLast = 0;      // our spawner waits for another player's: since, last
    uint32_t dropLogs = 0;
    int cullLogs = 0, wantedLogs = 0;
    struct ScreenTiles { bool on = false; int zone = 0, x0 = 0, x1 = 0, y0 = 0, y1 = 0; };
    ScreenTiles peerTiles[kMaxPlayers];
    uint32_t spriteTable = 0;   // the sprite types' table, as the game's own calls give it (Online_CreateSprite)
    // The course's own sounds (coins, blocks, enemies hit): made in the game where it happened, told to the
    // others (WorldSound), who play them unless their game made the same one itself.
    struct HeardSound { uint32_t id = 0, at = 0; float x = 0, y = 0; uint8_t kind = 0; int8_t slot = -1; bool matched = true; };
    HeardSound ownSounds[64], gotSounds[64];
    uint32_t ownSoundNext = 0, gotSoundNext = 0;
    struct SoundOut { uint16_t id = 0; int16_t arg = 0, x = 0, y = 0; bool hasArg = false; uint8_t kind = 0; };
    std::vector<SoundOut> soundsOut;
    uint32_t sentSounds = 0, playedSounds = 0, sameSounds = 0;
    bool playingRemoteSound = false;   // the pause menu open, the course going on (other players in it)
    uint32_t clearedCourse[kMaxPlayers] = {kNoCourse, kNoCourse, kNoCourse, kNoCourse,
                                           kNoCourse, kNoCourse, kNoCourse, kNoCourse};   // by server slot
    std::unordered_map<uint64_t, uint32_t> rideOffAt;   // Yoshi -> seq of our last get-off for it
    int timerLogs = 0;
    int movedLogs = 0;
    uint32_t coopHold = 0, coopFrom = 0, coopUntil = 0;   // remote 2's buttons (g.seq range)
    uint32_t coopShakeUntil = 0;   // remote 2 shaken
    bool starCoins[3] = {};           // taken in this course (by anyone): ours too
    struct TakenAt { float x, y; int area; };   // area -1: not known (an older build's report)
    std::vector<TakenAt> starCoinsTakenAt;   // where others took them: never made here
    uint32_t lastCoins[3] = {kCoinNotTaken, kCoinNotTaken, kCoinNotTaken};        // testing: NSMBW_ONLINE trace=<profile>
    // players touching: what this game does when its player lands on a remote one
    int stampOn = -1;                 // puppet under the local player in ccCheckStamp now
    uint32_t stampBy = 0;             // our Yoshi, when it is what comes down on them
    uint32_t stampYoshi = 0;          // ... or the Yoshi that one rides
    uint32_t stampCc = 0;
    uint32_t lastHitFrame[kMaxPlayers] = {};
    // Bouncing off each other (MayBounceOff), by the other's slot: g.seq when..., 0: not since.
    uint32_t knockedBy[kMaxPlayers] = {};    // ...they landed on our head, and we have not been on the ground since
    uint32_t bouncedOff[kMaxPlayers] = {};   // ...we bounced off theirs, and they have not been
    uint32_t headBounceLogs = 0;
    uint32_t sentHits = 0, gotHits = 0;
    // (testing: kills only as before, deleted nearby: noDeathCheck above)
    uint32_t autoHold = 0;

    // stats for the overlay / tests
    uint32_t sentKills = 0, gotKills = 0, sentTiles = 0, gotTiles = 0;
    uint32_t sentEntities = 0, appliedEntities = 0, sentItems = 0, gotItems = 0;

    // automatic course start
    uint32_t mapFrames = 0;      // frames on the world map in a row

    // entities: items spawned in this area (ours and the others'), who simulates which sprite
    struct NetItem {
        uint32_t actor = 0;
        int owner = -1;          // server slot that spawned it: it simulates it
        uint32_t born = 0;       // g.seq when it appeared here
        uint16_t profile = 0;
        float sx = 0.0f, sy = 0.0f;   // where it came out (the block)
    };
    // Yoshis: shared like course things (the one riding it, or else the nearest player, runs it), made
    // here when another game has one this game does not (out of a block there, or back in the course).
    std::unordered_map<uint64_t, uint32_t> yoshis;           // key -> actor here
    std::unordered_map<uint32_t, uint64_t> yoshiKeys;        // actor -> key
    std::unordered_map<uint64_t, uint32_t> yoshiSettings;
    std::unordered_set<uint64_t> hatched;                      // Yoshis that were here at some time in this course
    std::unordered_map<uint64_t, uint32_t> yoshiOtherColour;   // ours by its key, in another colour there -> since when
    std::unordered_map<uint64_t, uint32_t> yoshiThere;         // each other game's Yoshi: its settings (colour) there
    std::unordered_map<uint64_t, uint32_t> yoshiEggWait;       // Yoshi whose egg here is still to hatch -> since when
    uint32_t yoshiCounter = 0;
    int cullingYoshi = 0;
    // Things another player took that this player takes too (red coins, their ring): held on this
    // player until its game takes them.
    std::unordered_map<uint32_t, uint32_t> touchActors;      // actor -> frames left
    std::unordered_map<uint64_t, uint32_t> lastSentState, lastAppliedState;
    // Moving platforms: when each copy here was made (g.seq; moved back when run forward), frames
    // still to run forward, and those whose copy here is older than their runner's (ours to run).
    std::unordered_map<uint32_t, uint32_t> platformBorn;
    std::unordered_map<uint32_t, uint32_t> platformAhead;
    std::unordered_set<uint64_t> platformOlder;
    std::unordered_map<uint64_t, uint32_t> lastReportSeq;   // a followed enemy: when its runner last reported it
    uint32_t heldStateLogs = 0;
    // A followed platform: its runner's last report, how fast it goes, and what is still to be put right here
    // (errX/errY); fixed: its own moves put it back each frame (its place comes from a count), so the
    // difference is kept on (offX/offY) instead of made once.
    uint32_t tileWreck = 0;
    uint32_t centreKick = 0;   // testing (centrekick=N)
    struct PlatTrack {
        float x = 0, y = 0, vx = 0, vy = 0, errX = 0, errY = 0, offX = 0, offY = 0, lastX = 0, lastY = 0;
        double at = 0;
        uint32_t bad = 0, searched = 0, angleBad = 0, speedBad = 0;
        int fixed = 0, turn = 0;
        uint16_t angle = 0;
        bool seen = false, wrote = false;
    };
    struct PlatSent { float x = 0, y = 0; int dirX = 0, dirY = 0; uint16_t angle = 0; int dirA = 0; bool seen = false; };
    std::unordered_map<uint64_t, PlatSent> platSent;   // a platform we run: where it was, which way it went
    uint32_t platReports = 0, platFrames = 0, platStatsAt = 0, rideLogs = 0;
    // What another player stands on, as its game says: a platform (its sprite, which of its surfaces), or nothing.
    struct Stepped { bool told = false, on = false; uint64_t key = 0; uint32_t part = 0, at = 0; };
    Stepped stepped[OnlineProto::kMaxPlayers];         // by server slot
    std::unordered_map<uint64_t, std::pair<double, int>> ghostTurn;   // the last report of each taken, and in how many on end its state was another
    float carOff[2] = {0.0f, 0.0f};                    // a car, from the one who sits in it (as ours is)
    bool carOffKnown = false;
    uint32_t sda = 0;                                    // r13
    float carZ = 0.0f;                                  // how far forward ours is, with us in it (one that waits is behind the scenery)
    uint32_t carSeated = 0;                             // stand-ins sitting in one now
    uint32_t carsShown = 0;                             // stand-ins in their cars (bit by index)
    struct EmptyCar { int slot = -1; float x = 0, y = 0; };   // where one was last sat in, from the screen's corner
    EmptyCar emptyCar[kMaxPlayers];
    uint32_t carBumpAt[kMaxPlayers] = {};               // our car and this stand-in's last hit each other (g.seq)
    bool carBumps = true;                              // testing (carbump=0): as before CarBumps
    uint64_t ourStep = 0;                              // the platform our player stands on (0: none)
    uint32_t ourStepPart = 0, ourStepTold = 0, ourStepOff = 0;
    // An enemy, item or Yoshi we run, as the others last heard of it: told again once what they make of that is off
    // (see SyncEntities).
    struct EntSent {
        bool sent = false;
        float pos[2] = {}, speed[2] = {};    // (speed: as they go on with it; held or ridden: the place on its player)
        uint32_t state = 0, at = 0;
        uint8_t direction = 0, flags = 0, again = 0;
        int16_t angle = 0, animRate = 0;
        uint16_t gen = 0, anim = 0;
        float animFrame = 0;
        float was[2] = {};                   // where it was the frame before
        uint32_t wasAt = 0;
    };
    std::unordered_map<uint64_t, EntSent> entSent;
    uint32_t entFrames = 0;                            // (for the log: so many frames of things run, so many reports)
    uint32_t entReports = 0, coinsLeft = 0, entStatsAt = 0;
    struct CoinHome { float x = 0, y = 0; uint32_t state = 0; };
    std::unordered_map<uint64_t, CoinHome> coinHome;   // a coin as it was first seen here
    struct SlotScreen { bool here = false; float cam[4] = {}; };
    SlotScreen slotScreen[OnlineProto::kMaxPlayers];   // every other player in this area, by server slot: their screen
    std::unordered_map<uint64_t, uint32_t> goneTold;   // when we last told of one that went off (goneOff)
    uint32_t goneHeard = 0;                            // who was here then (a bit a slot)
    uint32_t clockTimer = 0, clockFrames = 0;          // the course's clocks the frame before (ReadLocal)
    struct StandIn { uint32_t on = 0; float dy = 0; int steady = 0; };
    StandIn standOn[OnlineProto::kMaxPlayers];         // the platform (dRide_ctr_c) each stand-in stands on
    std::unordered_map<uint64_t, PlatTrack> platTrack;   // a followed platform: its runner's last report, how fast
    uint32_t platformLogs = 0;
    uint32_t stateLogs = 0;
    uint32_t gotShots = 0;
    int shotLogs = 0;
    int freezeLogs = 0;
    int heldLogs = 0;
    uint64_t eatenBy = 0;             // the Yoshi (key) that has this player in its mouth, in its rider's game
    int eatenBySlot = -1;             // its rider (server slot)
    uint32_t eatenStage = 0;          // 1 on the tongue, 2 in the mouth
    float eatenDx = 45.0f;            // how far in front of that Yoshi we are held
    uint64_t poundedYoshi = 0;        // the Yoshi whose rider we just ground-pounded off it, on foot (ours to land on)
    uint32_t poundedAt = 0;
    uint32_t eatenAlone = 0;          // frames nobody has been riding it, as heard here
    uint32_t eatenNotIn = 0;          // frames our player has not been in its eaten state
    uint32_t letOutAt = 0, letOutFirst = 0;   // asked to be let out: the last time, the first (course frames, 0: not)
    uint64_t weAte[kMaxPlayers] = {};           // by puppet: our Yoshi (key) that has them, told to their game
    uint32_t weAteLost[kMaxPlayers] = {};       // frames our Yoshi has not had them any more, their game not told
    uint32_t plStateLogs = 0;
    uint32_t stompTarget = 0, stompFrames = 0;   // testing
    uint32_t shakeUntil = 0;
    std::FILE* recordFile = nullptr;                       // testing: "record=<file>": our remote, in courses
    uint64_t recordedAt = ~0ull;                           // (entry << 32 | frame) last written
    // "replay=<file>;replaybase=<ms>;replayat=<ms>": a recording played back in courses, on the clock: the
    // input recorded at wall time replaybase + t is played at replayat + t (games on one PC share the
    // clock, so several replays keep the timing they were recorded with, between them too).
    std::vector<std::pair<long long, WiiRemoteInput::KpadSample>> replay;
    long long replayBase = 0, replayAt = 0;
    size_t replayIndex = 0;
    uint32_t replayLogs = 0;
    uint32_t grabWait = 0;    // testing: "grab" waits until we stand next to this player, then spins
    uint32_t grabExtra = 0;   // testing: "grabN" holds on N frames longer (carrying)
    // Yoshis another player rides: their latest report, and when (seq); this game shows them as posed.
    std::unordered_map<uint64_t, OnlineProto::EntityState> yoshiRemote;
    std::unordered_map<uint64_t, uint32_t> yoshiRemoteSeq;   // last report saying it is ridden
    std::unordered_map<uint64_t, uint32_t> yoshiAnimSeq;     // last report at all
    std::unordered_map<uint64_t, uint32_t> yoshiRunAt;       // last frame this game ran it (and told of it)
    std::unordered_map<uint64_t, int> yoshiRemoteSlot;
    std::unordered_map<std::string, uint32_t> plStates;   // player state ids by name, as seen
    uint32_t execActor = 0;                // the actor whose execute runs now (dActor_c::preExecute)
    uint32_t redTakenSeq = 0;              // when a red coin of this game last went (its reward is this player's)
    bool redStarted = false;               // someone in this course took the red ring (or a red coin)
    std::unordered_set<uint64_t> redTaken; // the red coins taken since the ring was, by anyone: every player's count
    bool redRingOwed = false;              // the ring was taken where ours is not made yet: taken as it is
    uint32_t redRingHeard = 0, redResent = 0;   // when another player's ring came in; when we last told our coins again
    uint32_t redRing = 0, redRingFlag = 0;      // this area's red ring (its actor, its sprite's flag)
    bool redRingGone = false;                   // it has been gone through (daEnRedRing_c::StateID_Kill) and its time runs
    int redEvent = -1;                          // the event flag the ring sets while its time runs (the coins are out by it)
    uint64_t redFlagsBefore = 0;                // the event flags while the ring waited
    uint32_t redGoneAt = 0;                     // when ours was gone through (seq)
    uint32_t redOffHeld = 0;                    // another game put that event out (it took the last coin): held here since (seq)
    float stompLift = 28.0f;
    uint32_t headOfLogs = 0;
    int carriedPuppet = 0;                 // the puppet our player lifted (its game told of it)
    // What each stand-in's player holds in its game (a shell, a frozen enemy: kEntHeld): our copy is kept in
    // its hands, at the same place from it as there, when the stand-in is posed (PlaceHeldBy).
    struct HeldThing {
        uint32_t actor = 0;
        float dx = 0, dy = 0;
        uint32_t seenAt = 0;   // g.seq of the last report
        uint32_t since = 0;    // g.seq of the first
        uint16_t profile = 0;  // the actor's, to know it is still the same one
    };
    HeldThing heldBy[OnlineProto::kMaxPlayers];
    OnlinePlayback::PlayClock playClock[8];   // which of each other player's frames is shown
    uint32_t ourHeld = 0, ourHeldSince = 0, ourHeldLast = 0;   // what our player holds of another's (OwnEnemy)
    std::unordered_map<uint64_t, bool> heldSent;   // (for the log: held by our player when last sent)
    // Ice blocks as they run (daIce_c::execute): the enemy's id each one holds -> the block, and when seen.
    struct IceSeen { uint32_t ice = 0; uint32_t seenAt = 0; };
    std::unordered_map<uint32_t, IceSeen> iceByParent;
    uint32_t ourIce = 0, ourIceState = 0;   // the block our player picked up (daIce_c::setCarry), its carry state
    uint32_t releasedState = 0;            // and the state it went to when let go, sent next frame
    int releasedPuppet = 0;
    int carriedBy = 0;                     // the puppet whose player holds ours
    Puppet::Arms ourArms;                  // held up: our own upper body's (HeldArms)
    uint32_t armsLogs = 0;
    bool othersHere = false;   // a puppet shown: another player in this area
    uint32_t bossFrame = 0x80000000u;   // course frame a boss was last seen in this area
    std::unordered_map<uint32_t, uint32_t> bossSince;   // boss actor -> its state when first seen (this area)
    std::unordered_set<uint32_t> bossSettled;           // boss actors past that first state (their intro)
    // Enemies that take several hits (see DamageTick).
    struct HitsSeen { int32_t last, least; uint32_t toldAt; };
    std::unordered_map<uint32_t, HitsSeen> hits;        // actor -> its counter as last seen, and at its healthiest
    struct BridgeTold { bool known = false, over = false; int32_t value = 0; uint32_t since = 0; };
    BridgeTold bridgeTold;                              // Bowser on his bridge: what he has left in the others' games
    struct ShotHit { uint32_t at; bool shown; };
    std::unordered_map<uint32_t, ShotHit> shotHits;     // actor -> the last shot that touched it (shown: another player's)
    uint32_t carProp[2] = {};                           // how a car's propeller turns
    uint32_t carLetter[kMaxPlayers] = {};               // whose letter is on their clown car
    struct Throw { uint32_t id, settings; uint16_t profile; float x, y, vx, vy; uint32_t at; };
    struct Burst { uint32_t id, meteor; uint64_t key; uint32_t at; };
    std::vector<Burst> bursts;                           // shots put on meteors shot in another game
    std::unordered_set<uint64_t> meteorsBurst, meteorsOpened;   // shot; and what was in them let out
    uint64_t meteorKey = 0;                              // the meteor being shot (its bubble is shared by it)
    uint32_t meteorAt = 0;                               // since when
    std::vector<Throw> throwsToTell, throwsToSet;       // Bowser's (see ThrowTick)
    struct FireTold { uint32_t id; Event e; };
    std::vector<FireTold> firesToTell;                  // fire from the side, till its target is set (ThrowTick)
    uint32_t throwCount = 0;                            // ours, numbered
    std::unordered_map<uint32_t, uint32_t> thrown;      // those about: actor id -> who threw it << 24 | its number
    std::unordered_set<uint32_t> throwsBroken;          // broken on a player, in any game
    std::unordered_set<uint32_t> shownShots;            // ids of other players' shots made here
    std::unordered_map<uint32_t, uint32_t> solidAt;     // boss -> when our player last hit it (not with a shot)
    std::unordered_map<uint32_t, uint32_t> safeTill;    // boss -> hit in another game: not touched by our player until
    std::unordered_map<uint64_t, int> beatenBy;         // boss beaten in another game: its defeat to be played here
    struct ItemGiven { int slot = -1; uint32_t at = 0; };
    std::unordered_map<uint64_t, ItemGiven> itemGiven;  // item (key) -> whose it is, and since when (ItemHeldOff)
    std::unordered_map<uint64_t, uint32_t> itemAsked;   // item (key) -> when we asked for it
    std::unordered_map<uint64_t, uint32_t> itemTouched; // item (key) -> when our player touched it, waiting for the word
    int donutDepth = 0;                                 // a donut block being set off right now
    struct Donut { uint32_t id = 0, seen = 0, born = 0; };
    std::unordered_map<uint32_t, Donut> donuts;         // donut blocks set off here (actors)
    uint32_t donutLogs = 0, spikeLogs = 0;
    struct Screw {
        float value = 0.0f, shown = 0.0f, rate = 0.0f;   // as it was last frame; where we show another's; how fast it goes
        float angle = 0.0f, angleRate = 0.0f;            // another's: how it is turned, and how fast
        uint16_t toldAngle = 0;
        double toldAt = 0.0;
        uint32_t turnedAt = 0;                           // our player last spun on it
        uint32_t othersAt[kMaxPlayers] = {};             // (by player) theirs did, as seen here
        bool seen = false, followed = false;
    };
    std::unordered_map<uint32_t, Screw> screws;         // corkscrews: how far up, as we last left them
    std::unordered_map<uint64_t, float> itemAwayWas;    // item (key) -> how far our player was from it
    uint32_t hitLogs = 0, itemWaitLogs = 0;
    // A boss's intro, here and in the others' games (see IntroTick).
    uint32_t fightOnFor = 0;                            // frames another's fight has been on here and ours not
    int fightShield = 0;                                // coming into a fight: 1 to be protected, 2 protected (intro still to come), 3 done
    int introPhase = 0;                                 // 0 none, 1 running, 2 over (the fight is on)
    uint32_t introFrames = 0;                           // how far ours is
    uint16_t introId = 0;
    int introTold = 0;
    uint32_t introToldAt = 0;
    struct TheirIntro { uint16_t course = 0xFFFF; uint8_t area = 0; int phase = 0; uint16_t id = 0; uint32_t frames = 0, at = 0; };
    TheirIntro theirIntro[kMaxPlayers];
    bool aheadRun = false;                              // the game runs on unseen, right now
    uint32_t aheadAt = 0, aheadFrames = 0;              // when it last did, how many frames of this intro
    float aheadCover = 0.0f;                            // the screen covered meanwhile
    uint32_t aheadMark = 0, aheadSince = 0;             // how far the intro's own steps are, and since which frame
    bool aheadStuck = false;                            // it waits for something running on does not bring
    uint32_t musicStopAt = 0, heldMusic = 0;            // the course's music told to stop; music held till it has
    std::unordered_set<uint64_t> respawned;             // bosses brought back for this visit to their room
    const char* deleteWhy = "";                         // testing: which of ours deletes an actor
    std::unordered_set<uint64_t> bossCheck;             // testing: bosses that should be back in this room
    uint32_t bossCheckAt = 0;
    uint32_t deleteCaller = 0;   // testing: the guest code deleting an actor now
    std::unordered_set<uint64_t> bossKeys;              // this course's bosses (theirs too, by their kills)
    uint32_t stopLogs = 0;
    uint32_t frameCount = 0;       // every frame FilterInput sees (menus too)
    uint32_t onePlayerLogs = 0;
    uint8_t lastStop = 0;
    int spriteDepth = 0;                                      // inside the course sprite spawner
    uint32_t itemCounter = 0;
    std::unordered_map<uint64_t, NetItem> netItems;           // item key -> its actor here
    std::unordered_map<uint32_t, uint64_t> actorToNet;        // actor -> item key
    std::unordered_map<uint64_t, uint32_t> keyToFlag;         // course sprite key -> its spawn flag byte
    std::unordered_map<uint64_t, int> entityOwner;            // course sprite key -> who simulates it
    std::unordered_map<uint64_t, uint16_t> entityGen;         // its ownership generation (EntityState::gen)
    std::unordered_map<uint64_t, uint32_t> genChangedAt;      // seq it last changed hands
    std::unordered_map<uint64_t, uint32_t> nearerSince;       // seq our player became much nearer than its runner
    std::unordered_map<uint32_t, uint32_t> localTouch;        // actor -> when (seq) our player last touched it
    struct TouchFrom { uint32_t state, at; };
    std::unordered_map<uint32_t, TouchFrom> touchFrom;        // actor -> the state it was in as our player touched it
    uint32_t enemyTurn = 0;                                   // the enemy whose turn (fBase_c::executePack) runs now
    int targetLogs = 0;
    std::unordered_map<uint64_t, uint32_t> lastRemoteState;   // key -> the state its runner last sent
    std::unordered_map<uint64_t, uint32_t> stateMismatch;     // key -> frames our copy's state has differed
    uint32_t ownerLogs = 0;
    std::unordered_map<uint64_t, uint32_t> lastSentFrame;     // entity key -> when we last sent it

    bool localDead = false;       // our player died for good (the course starts again for us)
    struct Join {                            // coming into an auto-scrolling course under way (JoinFollow)
        bool car = false;             // by our clown car (JoinByCar)
        bool making = false;                 // the stage is being made for it
        bool following = false;              // made: our player is kept on that one
        bool carPlaced = false;       // ours stands at our own number's place (PlaceOurCar)
        bool carHad = false;          // we have sat in it (SeatAtStart)
        bool inFinal = false;         // Captain Bowser was in his final attack, or past it, before we were in
        int slot = -1;
        uint8_t area = 0;
        float x = 0, y = 0;
        uint32_t seq = 0;                    // their state last copied
        uint32_t frames = 0, ready = 0;
        uint32_t after = 0;                  // let go: frames more it is not lifted
        bool Placing() const { return following || after != 0; }
    } join;
    std::unordered_map<uint64_t, uint32_t> tileAt, ownTileAt;   // g.tiles' key -> g.seq when last told of; and by us
    std::unordered_map<uint64_t, uint32_t> usedAt;              // usedBlocks' key -> g.seq when told of
    int blockLogs = 0;
    std::map<uint64_t, uint8_t> usedBlocks;     // blocks used or broken here or there (BlockKey): what is known of them
    struct PendingUsed { uint64_t key; uint32_t due; };
    std::vector<PendingUsed> pendingUsed;       // told of by another game: ours is seen to then
    bool revealing = false;                     // a hidden block hit in another game being shown here
    std::unordered_map<uint64_t, Event> spawns; // items that came out in the others' games, wherever we were
    std::unordered_map<uint64_t, uint32_t> lateItemAt;
    uint32_t usedLogs = 0;
    std::unordered_set<uint32_t> clockMovers;   // dPosGoAndComeExeFrm_c's placed by the stage's frame count
    uint32_t clockLogs = 0;
    uint16_t autoRan = 0;                    // frames the auto-scroll has run in this area
    uint32_t pswBits = 0;                    // dPSwManager_c's switches on, as last seen
    uint32_t pswTime[4] = {};
    double hipLandMs = 0;                    // when our player's ground pound landed (0: none waiting)
    uint32_t hipLandType = 0;
    float hipLandX = 0, hipLandY = 0;        // and where
    float remoteHipX[kMaxPlayers] = {}, remoteHipY[kMaxPlayers] = {};
    double remoteHipMs[kMaxPlayers] = {};    // when another player's ground pound landing came in (0: none waiting)
};
Game g;
// What our spawners let out and is still about (crates, barrels, spiked balls from the side: made as they are let out, never
// from a report), as it was told: told once more to a player who comes into the area later (DropResendTick).
// (Others' too, as they told them: one that went off our screen and comes back, or that we come to, is made from it.)
std::unordered_map<uint64_t, OnlineProto::Event> g_ownDropEvents;
std::unordered_map<uint64_t, uint32_t> g_madeAgainAt;   // (not over and over at the screen's edge)
std::unordered_map<uint64_t, uint32_t> g_riddenRunner;   // a lift that goes while stood on (GoesWhenRidden): its state in its runner's game, as last told
std::unordered_map<uint32_t, uint32_t> g_blockHitByUs;   // a block actor our player has just hit -> when (OwnEnemy)
// Made again from its game's word only what lasts: a Bullet Bill, a Lakitu's Spiny, a Spike's ball, a big Goomba's halves,
// a fire Piranha Plant's fireball (five seconds on its way: three of four games lacked the first ones of 1-25's second
// area, let out before they were in it), and what spawners let out. A Bro's hammer or fireball is over in a second.
bool LastingShot(uint16_t profile) {
    return profile == 57 || (profile >= 127 && profile <= 130) || profile == 290 || profile == 51 || profile == 374 || profile == 106;
}
uint32_t g_dropResendAt[OnlineProto::kMaxPlayers][2] = {};
bool g_dropPeerHere[OnlineProto::kMaxPlayers] = {};

constexpr uint16_t kSpriteCar = 13;   // the players' clown cars
uint64_t SpriteKey(uint8_t area, uint16_t type, uint16_t x, uint16_t y) {
    return (static_cast<uint64_t>(area) << 48) | (static_cast<uint64_t>(type) << 32) |
           (static_cast<uint64_t>(x) << 16) | y;
}
// Kill events carry the key as a = area << 16 | type, b = x << 16 | y.
uint64_t KeyFromEvent(const Event& e) {
    return SpriteKey(static_cast<uint8_t>(e.a >> 16), static_cast<uint16_t>(e.a), static_cast<uint16_t>(e.b >> 16),
                     static_cast<uint16_t>(e.b));
}

// The game player number a stand-in is made as: 1-3, then 1-3 again.
int PuppetNumber(int puppet) { return 1 + (puppet - 1) % (kPuppetSlots - 1); }

int PuppetIndex(uint32_t actor) {
    if (!g.active || actor == 0) return -1;
    for (int i = 1; i < kMaxPlayers; ++i) {
        if (g.puppets[i].actor == actor) return i;
    }
    return -1;
}

// Server slot <-> local puppet slot (stand-in 1-3), as AssignPuppets chose.
int ServerSlotOfPuppet(int local) {
    if (g.localSlot < 0 || local < 1 || local >= kMaxPlayers) return -1;
    const int s = g.puppetServer[local];
    return s >= 0 && s < kMaxPlayers && s != g.localSlot ? s : -1;
}
int PuppetOfSlot(int slot) {
    if (slot < 0 || slot == g.localSlot) return -1;
    for (int i = 1; i < kMaxPlayers; ++i) if (g.puppetServer[i] == slot) return i;
    return -1;
}

// Up to 8 players in a room, 3 stand-ins in the game: each stand-in is one of the others, those in our
// course first (then anyone connected, who may come in later), kept as long as they stay in it. A
// stand-in given to another player is the same actor, its pose started over.
void AssignPuppets(const OnlineClient::View& view) {
    if (g.localSlot < 0) return;
    auto here = [&](int s) {
        return s >= 0 && s < kMaxPlayers && s != g.localSlot && view.peers[s].connected &&
               (!g.inCourse || view.peers[s].course == g.course);
    };
    bool used[kMaxPlayers] = {};
    for (int i = 1; i < kMaxPlayers; ++i) {
        int& s = g.puppetServer[i];
        if (s >= 0 && (s >= kMaxPlayers || s == g.localSlot || !view.peers[s].connected)) s = -1;
        if (s >= 0) used[s] = true;
    }
    auto give = [&](int i, int c) {
        int& s = g.puppetServer[i];
        if (s >= 0) used[s] = false;
        s = c;
        used[c] = true;
        Puppet& p = g.puppets[i];
        Puppet fresh;
        fresh.actor = p.actor;
        fresh.character = p.character;
        fresh.goneId = p.goneId;
        fresh.goneAt = p.goneAt;
        p = fresh;
        if (g.assignLogs++ < 100) OLOG("online: stand-in %d is player %d now\n", i, c + 1);
    };
    for (int i = 1; i < kMaxPlayers; ++i) {
        if (here(g.puppetServer[i])) continue;
        for (int c = 0; c < kMaxPlayers; ++c) {
            if (!used[c] && here(c)) { give(i, c); break; }
        }
    }
    for (int i = 1; i < kMaxPlayers; ++i) {
        if (g.puppetServer[i] >= 0) continue;
        for (int c = 0; c < kMaxPlayers; ++c) {
            if (!used[c] && c != g.localSlot && view.peers[c].connected) { give(i, c); break; }
        }
    }
}

// ---- remote poses ----
struct Pose {
    PlayerState s;
};

// The state to show for a peer now: interpolated between the two samples around (now - delay) on
// the sender's own frame clock.
// The screen, as the game has it after dBgGm_c::execute: dBgParameter_c (+56 left, +60 top, +64 width,
// +68 height, +72/+76 its far corner, +96/+100 where it is before shaking) and dBgGm_c +0x90000 (+56/+60,
// its own eased place).
constexpr uint32_t kBgGmInstance = 0x80429DD0u;
constexpr uint32_t kCamParamFields[8] = {56, 60, 64, 68, 72, 76, 96, 100};
void ReadCamera(float* cam) {
    const uint32_t param = Memory::Read32(kBgParameter), gm = Memory::Read32(kBgGmInstance);
    for (float* c = cam; c < cam + 10; ++c) *c = 0.0f;
    if (!InMem(param) || !InMem(gm)) return;
    for (int i = 0; i < 8; ++i) cam[i] = RdF(param + kCamParamFields[i]);
    cam[8] = RdF(gm + 0x90000u + 56);
    cam[9] = RdF(gm + 0x90000u + 60);
}
void WriteCamera(const float* cam) {
    const uint32_t param = Memory::Read32(kBgParameter), gm = Memory::Read32(kBgGmInstance);
    if (!InMem(param) || !InMem(gm)) return;
    for (int i = 0; i < 10; ++i) if (!std::isfinite(cam[i])) return;
    for (int i = 0; i < 8; ++i) Memory::WriteFloat32(param + kCamParamFields[i], cam[i]);
    Memory::WriteFloat32(gm + 0x90000u + 56, cam[8]);
    Memory::WriteFloat32(gm + 0x90000u + 60, cam[9]);
}

bool PeerPose(const OnlineClient::PeerView& p, double now, Pose& out) {
    if (!p.connected || p.samples == 0) return false;
    const OnlineClient::Sample* newer = &p.recent[0];
    if (now - newer->arrivedMs > 3000.0) return false;   // that player's game has stalled: hide
    // In sender frames: the same one for all that ask in this frame of ours.
    const double t = g.playClock[p.slot & 7].At(g.seq, now, p.offsetMs, p.delayMs, newer->state.seq);
    if (t >= newer->state.seq || p.samples == 1) {
        out.s = newer->state;   // past the newest: hold it (no guessing ahead)
        return true;
    }
    for (int i = 1; i < p.samples; ++i) {
        const OnlineClient::Sample* older = &p.recent[i];
        if (older->state.seq <= t) {
            const double span = static_cast<double>(newer->state.seq - older->state.seq);
            const float k = span > 0 ? static_cast<float>((t - older->state.seq) / span) : 1.0f;
            const bool jump = std::fabs(newer->state.pos[0] - older->state.pos[0]) > 128.0f ||
                              std::fabs(newer->state.pos[1] - older->state.pos[1]) > 128.0f ||
                              newer->state.area != older->state.area;
            out.s = k < 0.5f ? older->state : newer->state;
            if (!jump) {
                for (int a = 0; a < 3; ++a) out.s.pos[a] = older->state.pos[a] + (newer->state.pos[a] - older->state.pos[a]) * k;
                for (int a = 0; a < 2; ++a) out.s.scroll[a] = older->state.scroll[a] + (newer->state.scroll[a] - older->state.scroll[a]) * k;
                for (int a = 0; a < 10; ++a) out.s.cam[a] = older->state.cam[a] + (newer->state.cam[a] - older->state.cam[a]) * k;
                if (older->state.anim == newer->state.anim) {
                    // (States come some frames apart: one that went round in between runs on to its end, not back.)
                    const float rate = older->state.animRate, from = older->state.animFrame, to = newer->state.animFrame;
                    const float back = to - rate * static_cast<float>((1.0f - k) * span);
                    if (rate > 0.0f && to < from && span > 1.0) out.s.animFrame = back >= 0.0f ? back : from;
                    else out.s.animFrame = from + (to - from) * k;
                }
            }
            return true;
        }
        newer = older;
    }
    out.s = p.recent[p.samples - 1].state;   // older than everything we kept
    return true;
}

// ---- puppets ----
// Who plays which character (daPyMng_c::mPlayerType) is the game's again once the course is left. The map
// looks each character up in it: with a stand-in's left there, one of the four was in it twice and
// another not at all (its lives shown as the layout's own "44", and number -1 used for it).
void RestorePlayerTypes() {
    if (!g.typesKept) return;
    g.typesKept = false;
    for (int no = 1; no < 4; ++no) Memory::Write32(kPlayerType + 4 * no, g.typesBefore[no]);
    uint32_t seen = 0;
    for (int no = 0; no < 4; ++no) seen |= 1u << (Memory::Read32(kPlayerType + 4 * no) & 31u);
    if (seen != 0xF) {   // (not each once: the ones left over, in order)
        seen = 1u << (Memory::Read32(kPlayerType) & 31u);
        for (int no = 1; no < 4; ++no) {
            uint32_t c = 0;
            while (c < 3 && (seen & (1u << c)) != 0) ++c;
            seen |= 1u << c;
            Memory::Write32(kPlayerType + 4 * no, c);
        }
    }
    OLOG("online: the course left: characters %u %u %u %u again\n", Memory::Read32(kPlayerType),
         Memory::Read32(kPlayerType + 4), Memory::Read32(kPlayerType + 8), Memory::Read32(kPlayerType + 12));
}

void MakePuppet(int i, uint8_t character, float x, float y, float z) {
    const int no = PuppetNumber(i);
    Memory::Write32(kPlayerType + 4 * no, character);
    g.puppets[i].character = character;
    GuestCall call;
    const uint32_t pos = call.Scratch(0), ang = call.Scratch(16);
    Memory::WriteFloat32(pos, x);
    Memory::WriteFloat32(pos + 4, y - 4096.0f);   // out of the way until posed
    Memory::WriteFloat32(pos + 8, z);
    Memory::Write16(ang, 0); Memory::Write16(ang + 2, 0); Memory::Write16(ang + 4, 0);
    call.c->gpr[3] = kProfilePlayer;
    call.c->gpr[4] = static_cast<uint32_t>(no);   // settings: player number, normal start
    call.c->gpr[5] = pos;
    call.c->gpr[6] = ang;
    call.c->gpr[7] = 0;
    const uint32_t actor = call.Run(kFnConstruct);
    g.puppets[i].actor = InRam(actor) ? actor : 0;
    OLOG("online: puppet %d (P%d, as player %d) -> actor %08X, character %u\n", i, ServerSlotOfPuppet(i) + 1, no, actor, character);
}
// Each number the first stand-in's again (stand-ins 4-7 are made with the same ones).
void PuppetNumbersBack() {
    for (int no = 1; no < kPuppetSlots; ++no) {
        const uint32_t a = g.puppets[no].actor;
        if (!InRam(a)) continue;
        Memory::Write32(kPlayerIds + 4 * no, Memory::Read32(a));
        Memory::Write32(kPlayerType + 4 * no, g.puppets[no].character);
    }
}

void CreatePuppets() {
    for (Puppet& p : g.puppets) p = Puppet();
    if (!g.typesKept) {
        for (int no = 0; no < 4; ++no) g.typesBefore[no] = Memory::Read32(kPlayerType + 4 * no);
        g.typesKept = true;
    }
    const uint32_t local = GetPlayer(0);
    float x = 0, y = 0, z = 0;
    if (local) { x = RdF(local + kActPos); y = RdF(local + kActPos + 4); z = RdF(local + kActPos + 8); }
    OnlineClient::View view;
    OnlineClient::GetView(view);
    AssignPuppets(view);
    // The game has players 0-3: stand-ins 1-3 are players 1-3, and stand-ins 4-7 (8 players a room) are
    // made as players 1-3 again. The game keeps one actor a number (daPyMng_c::setPlayer, mPlayerType):
    // those stay stand-ins 1-3's; the others are only ours to pose.
    for (int i = 1; i < kMaxPlayers; ++i) {
        const int no = PuppetNumber(i);
        if (Memory::Read32(kPlayerEntry + 4 * no) != 0) continue;   // the game's own player (couch, cutscenes)
        if (i >= kPuppetSlots && ServerSlotOfPuppet(i) < 0) continue;   // stand-ins 4-7: only for someone
        // The model is the one that player plays as (dAcPy_c's create makes it from mPlayerType[its
        // number]): their own game's player 1 character, sent with their state. Unknown yet (no state
        // from them): Mario, what everyone's player 1 is in Newer.
        const int server = ServerSlotOfPuppet(i);
        uint8_t character = 0;
        if (server >= 0 && view.peers[server].samples > 0 && view.peers[server].recent[0].state.character <= 3) {
            character = view.peers[server].recent[0].state.character;
        }
        MakePuppet(i, character, x, y, z);
    }
    PuppetNumbersBack();
}

void HidePuppet(Puppet& pp) {
    const uint32_t a = pp.actor;
    pp.shown = false;
    // Far below the course: invisible (draw is skipped too) and touching nothing.
    Memory::WriteFloat32(a + kActPos + 4, -100000.0f);
    Memory::WriteFloat32(a + kActSpeed, 0);
    Memory::WriteFloat32(a + kActSpeed + 4, 0);
}

// A stand-in is made as the area is, with the character its player had told by then: Mario for one not here yet. When
// they come in as someone else, it is made again as them: the old one out first (its memory), then the new one.
void RemakePuppets(const OnlineClient::View& view) {
    if (g.tearingDown || g.coop || g.courseFrames < 30 || Memory::Read8(kSceneStopNow) != 0 || !InRam(g.localPlayer)) return;
    for (int i = 1; i < kMaxPlayers; ++i) {
        Puppet& pp = g.puppets[i];
        const int slot = ServerSlotOfPuppet(i);
        const bool known = slot >= 0 && view.peers[slot].connected && view.peers[slot].samples > 0 &&
                           view.peers[slot].recent[0].state.character <= 3;
        const uint8_t character = known ? view.peers[slot].recent[0].state.character : pp.character;
        if (pp.goneId != 0) {
            GuestCall find;
            find.c->gpr[3] = pp.goneId;
            if (find.Run(kFnSearchBaseById) != 0 && g.seq - pp.goneAt < 60) continue;
            pp.goneId = 0;
            // (A player coming in stops everything else, and is in a demo, till it is in: a stand-in never gets there,
            // and the game stood still for good.)
            const uint32_t stops = Memory::Read32(kSceneStopNext), demo = Memory::Read32(kPlayersInDemo);
            MakePuppet(i, character, RdF(g.localPlayer + kActPos), RdF(g.localPlayer + kActPos + 4), RdF(g.localPlayer + kActPos + 8));
            OLOG("online: made again: stops %08X -> %08X, demo %08X -> %08X (as they were)\n", stops, Memory::Read32(kSceneStopNext), demo,
                 Memory::Read32(kPlayersInDemo));
            Memory::Write32(kSceneStopNext, stops);
            Memory::Write32(kPlayersInDemo, demo);
            PuppetNumbersBack();
            return;   // (one a frame)
        }
        if (!known || !InRam(pp.actor) || character == pp.character || pp.remakes >= 8) continue;
        const PlayerState& st = view.peers[slot].recent[0].state;
        if (st.course != g.course || g.carriedPuppet == i || g.carriedBy == i || pp.lifting || pp.riding || pp.thrownFrames != 0) continue;
        ++pp.remakes;
        OLOG("online: player %d is character %u, their stand-in %u: made again\n", slot + 1, character, pp.character);
        HidePuppet(pp);
        pp.goneId = Memory::Read32(pp.actor);
        pp.goneAt = g.seq;
        const uint32_t old = pp.actor;
        pp.actor = 0;
        const bool was = g.applyingRemote;
        g.applyingRemote = true;
        GuestCall gone;
        gone.c->gpr[3] = old;
        gone.Run(kFnDeleteRequest);
        g.applyingRemote = was;
        return;
    }
}

// The player we hold, on our screen: right over our head, where we hold it, every frame after our own
// player moved (not where its game last said it was, which is behind by the time it gets here).
void HoldCarried() {
    if (g.carriedPuppet <= 0 || g.carriedPuppet >= kMaxPlayers || !InRam(g.localPlayer)) return;
    const uint32_t a = g.puppets[g.carriedPuppet].actor;
    if (!InRam(a)) return;
    GuestCall call;
    call.c->gpr[3] = g.localPlayer;
    call.Run(kFnLiftUpOffset);
    const float up = static_cast<float>(call.c->fpr[1].d);
    Memory::WriteFloat32(a + kActPos, RdF(g.localPlayer + kActPos));
    Memory::WriteFloat32(a + kActPos + 4, RdF(g.localPlayer + kActPos + 4) + (up > 4.0f && up < 80.0f ? up : 28.0f));
    Memory::WriteFloat32(a + kActSpeed, RdF(g.localPlayer + kActSpeed));
    Memory::WriteFloat32(a + kActSpeed + 4, RdF(g.localPlayer + kActSpeed + 4));
}

// A Yoshi another player rides, here: posed as in the rider's game (its own moves would fight that), its
// model playing the animation it plays there.
// (Its rider ground-pounded by our player on foot: thrown off it, as their game will say in a moment. In couch
// co-op the one who pounded comes down on the Yoshi five frames later and has it: free here from the pound on.)
bool PoundedLoose(uint64_t key) { return key != 0 && key == g.poundedYoshi && g.seq - g.poundedAt < 90; }
bool RiddenElsewhere(uint64_t key) {
    if (PoundedLoose(key)) return false;
    auto it = g.yoshiRemoteSeq.find(key);
    return it != g.yoshiRemoteSeq.end() && g.seq - it->second < 30;
}
// Another game runs it (it sends it every frame): its animation comes from there.
bool AnimatedElsewhere(uint64_t key) {
    auto it = g.yoshiAnimSeq.find(key);
    return it != g.yoshiAnimSeq.end() && g.seq - it->second < 10;
}

// Coming out of its egg or block (daYoshi_c's StateID_BlockOut: the only state with these three status bits on).
bool YoshiHatching(uint32_t yoshi) {
    const auto status = [&](uint32_t n) { return ((Memory::Read32(yoshi + 0x1014 + 4 * (n >> 5)) >> (n & 31)) & 1u) != 0; };
    return InRam(yoshi) && status(151) && status(168) && status(170);
}

// A Yoshi ridden in another game, under its rider's stand-in (posed before it, this frame): in the rider's
// game the rider is always at the Yoshi's x and at its depth (the Yoshi's body then hides the far leg); the
// two arrive here separately smoothed, so the Yoshi takes them from the stand-in.
void SeatUnderRider(uint32_t yoshi) {
    const float yx = RdF(yoshi + kActPos), yy = RdF(yoshi + kActPos + 4);
    uint32_t rider = 0;
    float best = 48.0f;
    for (const Puppet& p : g.puppets) {
        if (p.actor == 0 || !p.shown) continue;
        const uint32_t mdl = Memory::Read32(p.actor + kPyMdl);
        if (!InRam(mdl) || Memory::Read32(mdl + kMdlAnm) != 0xFFFFFFFFu) continue;   // not in a ride animation
        const float dx = std::fabs(RdF(p.actor + kActPos) - yx), dy = std::fabs(RdF(p.actor + kActPos + 4) - yy);
        if (dx < best && dy < 64.0f) { best = dx; rider = p.actor; }
    }
    if (rider == 0) return;
    Memory::WriteFloat32(yoshi + kActPos, RdF(rider + kActPos));
    Memory::WriteFloat32(yoshi + kActPos + 8, RdF(rider + kActPos + 8));
    // Riding, as the game knows it (status 75, the Yoshi's id at +4104: dAcPy_c::getRideYoshi): the stand-in
    // then sits on the saddle and is drawn as a rider (dAcPy_c::executeLastPlayer -> setYoshiBackPos).
    Memory::Write32(rider + kPyStatus + 8, Memory::Read32(rider + kPyStatus + 8) | kRideYoshiBit);
    Memory::Write32(rider + kPyCarriedBy, Memory::Read32(yoshi));
}

// A stand-in that no longer plays a ride animation is off its Yoshi.
void UnseatPuppet(uint32_t a) {
    const uint32_t mdl = Memory::Read32(a + kPyMdl);
    if (!InRam(mdl) || Memory::Read32(mdl + kMdlAnm) == 0xFFFFFFFFu) return;
    const uint32_t st = Memory::Read32(a + kPyStatus + 8);
    if ((st & kRideYoshiBit) != 0) Memory::Write32(a + kPyStatus + 8, st & ~kRideYoshiBit);
    // What it is on: with anything left there it can never be lifted (dAcPy_c::setSpinLiftUpActor). Only we,
    // lifting it, may be there now.
    const uint32_t on = Memory::Read32(a + kPyCarriedBy);
    if (on != 0 && !(InRam(g.localPlayer) && on == Memory::Read32(g.localPlayer))) Memory::Write32(a + kPyCarriedBy, 0);
}

// A Yoshi ridden in another game runs nothing here, and kept the contact box of one nobody rides (a thin one
// at the saddle, to get on): landing on it was mostly missed. The ridden one's, as its game has it.
void RiddenYoshiBox(uint32_t yoshi) {
    const uint32_t rider = Memory::Read32(yoshi + kYoshiRider);
    if (rider == 0) Memory::Write32(yoshi + kYoshiRider, 0xFFFFFFFFu);   // (only looked at for "is there one")
    GuestCall call;
    call.c->gpr[3] = yoshi;
    call.Run(kFnYoshiSetCcData);
    Memory::Write32(yoshi + kYoshiCcTargets, Memory::Read32(yoshi + kYoshiCcTargets) | 4u);   // touches ours too
    if (rider == 0) Memory::Write32(yoshi + kYoshiRider, 0);
}

void PoseYoshi(uint32_t a, const OnlineProto::EntityState& st) {
    const uint32_t mdl = Memory::Read32(a + kYoshiMdl);
    if (!InRam(mdl)) return;
    {   // its tongue: out here when it goes out there (its eat state run here, for the tongue's own
        // motion; what the tongue catches is the rider's game's: Online_YoshiHitTongue)
        const bool out = (st.flags & kEntTongue) != 0;
        uint8_t& was = g.yoshiTongue[a];
        if (out && !was && Memory::Read32(a + kYoshiEatStateNow) == kYoshiStateEatNone) {
            GuestCall call;
            call.c->gpr[3] = a;   // (setEatAction waits for its rider's button: none here)
            call.c->gpr[4] = kYoshiStateEat;
            call.Run(kFnYoshiChangeEatState);
            ODBG("online: Yoshi copy %08X sticks its tongue out (eat state %08X)\n", a, Memory::Read32(a + kYoshiEatStateNow));
        }
        if (out && !was) g.yoshiTongueAt[a] = g.courseFrames;
        was = out ? 1 : 0;
        GuestCall call;
        call.c->gpr[3] = a;
        call.Run(kFnYoshiExecuteEatState);
        if (g.traceProfile == 5 && g.courseFrames == g.yoshiTongueAt[a] + 7) {
            OLOG("online: tongue7 copy mouth %u len %08X %08X %08X eat %08X\n", Memory::Read32(mdl + kYoshiMdlMouth),
                 Memory::Read32(mdl + 0x298), Memory::Read32(mdl + 0x29C), Memory::Read32(mdl + 0x2A0), Memory::Read32(a + kYoshiEatStateNow));
        }
    }
    if ((st.flags & kEntTongue) == 0) {   // cheeks out while its mouth is full there (the tongue out sets that bit too)
        const uint32_t flags = Memory::Read32(mdl + kYoshiMdlFlags);
        const uint32_t want = (st.flags & kEntMouthFull) != 0 ? (flags | kYoshiMouthFull) : (flags & ~kYoshiMouthFull);
        if (want != flags) Memory::Write32(mdl + kYoshiMdlFlags, want);
        // ...and the mouth state the model's cheeks grow from (they ease in and out by themselves).
        const uint32_t mouth = Memory::Read32(mdl + kYoshiMdlMouth);
        if ((st.flags & kEntMouthFull) != 0) {
            if (mouth != kYoshiMouthIn) Memory::Write32(mdl + kYoshiMdlMouth, kYoshiMouthIn);
        } else if (mouth == kYoshiMouthIn) {
            Memory::Write32(mdl + kYoshiMdlMouth, 0);
        }
    }
    if (g.traceProfile == 3 && g.seq % 20 == 0) {
        GuestCall f;
        f.c->gpr[3] = mdl + kMdlBanm;
        if (BanmOk(f.c->gpr[3])) f.Run(kFnBanmGetFrame); else f.c->fpr[1].d = 0.0;
        OLOG("online: Yoshi posed: anim %u frame %.1f here, sent %u frame %.1f rate %.2f\n", Memory::Read32(mdl + kMdlAnm),
             f.c->fpr[1].d, st.anim, st.animFrame, st.animRate / 256.0);
        for (const Puppet& p : g.puppets) {
            if (p.actor == 0 || !p.shown) continue;
            OLOG("online: seat here: rider %.1f,%.1f,%.1f b840 %u | yoshi %.1f,%.1f,%.1f b840 %u\n", RdF(p.actor + kActPos),
                 RdF(p.actor + kActPos + 4), RdF(p.actor + kActPos + 8), Memory::Read8(p.actor + 840), RdF(a + kActPos),
                 RdF(a + kActPos + 4), RdF(a + kActPos + 8), Memory::Read8(a + 840));
        }
    }
    if (st.anim < 0x200 && Memory::Read32(mdl + kMdlAnm) != st.anim) {
        const uint32_t vt = Memory::Read32(mdl);
        const uint32_t setAnm = InRam(vt) ? Memory::Read32(vt + kMdlVtSetAnm) : 0;
        if (InRam(setAnm)) {
            GuestCall call;
            call.c->gpr[3] = mdl;
            call.c->gpr[4] = st.anim;
            call.c->fpr[1].d = st.animRate / 256.0;
            call.c->fpr[2].d = 0.0;
            call.c->fpr[3].d = st.animFrame;
            call.Run(setAnm);
        }
    }
    {
        GuestCall play;
        play.c->gpr[3] = a + kYoshiMdlMng;
        play.Run(kFnMdlMngPlay);
    }
    GuestCall frame;
    frame.c->gpr[3] = mdl;
    frame.c->fpr[1].d = st.animFrame;
    frame.Run(kFnMdlSetFrame);
}

std::string StateName(uint32_t state);
bool NearScreen(float x, float y, float margin);
// Another player's sound effects, on its stand-in (positioned there), when it is in view here.
extern "C" void func_80057ED0(CpuContext* ctx);  // dAudio::SndObjctPly_c::startSound(id, flags)
extern "C" void func_80057F50(CpuContext* ctx);  // dAudio::SndObjctPly_c::startSound(id, short, flags)
void PlayPuppetSounds(Puppet& pp, uint32_t a, const PlayerState& st) {
    if (!pp.soundsKnown) {   // from now on
        pp.soundsKnown = true;
        pp.soundCount = st.soundCount;
        return;
    }
    const uint16_t fresh = static_cast<uint16_t>(st.soundCount - pp.soundCount);
    if (fresh == 0 || fresh > 0x8000) return;   // none new (or an older state)
    pp.soundCount = st.soundCount;
    if (g.sndOffset == 0 || !NearScreen(RdF(a + kActPos), RdF(a + kActPos + 4), 16.0f)) return;
    for (int i = std::min<int>(fresh, kStateSounds) - 1; i >= 0; --i) {   // oldest first
        if (st.sound[i] == 0) continue;
        GuestCall call;
        call.c->gpr[3] = a + g.sndOffset;
        call.c->gpr[4] = st.sound[i];
        const bool arg = (st.soundFlags & (1u << i)) != 0;
        if (arg) { call.c->gpr[5] = static_cast<uint32_t>(static_cast<int32_t>(st.soundArg[i])); call.c->gpr[6] = 0; }
        else call.c->gpr[5] = 0;
        g.playingRemoteSound = true;
        call.Run(arg ? 0x80057F50u : 0x80057ED0u);
        g.playingRemoteSound = false;
    }
}

// Stand-in `index` held up by another of the others (not us): that one's stand-in, or -1. The holder says so
// first (the lift starts in its game); the one held says when it is over (it flies off, drops, gets free).
// `at`: that holder as shown this frame.
int HolderOf(int index, const PlayerState& s, const OnlineClient::View& view, double now, Pose& at) {
    Puppet& pp = g.puppets[index];
    const int slot = ServerSlotOfPuppet(index);
    if ((s.flags & kPsDead) != 0) return -1;
    auto shown = [&](int puppet, int server) {
        return puppet >= 1 && puppet != index && g.puppets[puppet].shown && InRam(g.puppets[puppet].actor) &&
               PeerPose(view.peers[server], now, at) && at.s.course == g.course && at.s.area == g.area &&
               (at.s.flags & kPsVisible) != 0;
    };
    if ((s.flags & kPsCarried) != 0) {
        const int by = (s.autoFlags >> kAutoHoldShift) - 1;
        if (by < 0 || by >= kMaxPlayers) return -1;
        pp.letGoBy = by;
        const int puppet = PuppetOfSlot(by);
        return shown(puppet, by) ? puppet : -1;
    }
    for (int by = 0; by < kMaxPlayers; ++by) {
        const int puppet = PuppetOfSlot(by);
        if (!shown(puppet, by)) continue;
        const bool holds = (at.s.flags & kPsCarried) == 0 && (at.s.autoFlags >> kAutoHoldShift) == slot + 1;
        if (by == pp.letGoBy) {
            if (!holds) pp.letGoBy = -1;   // both say it is over: the next lift counts again
            continue;
        }
        if (holds) return puppet;
    }
    return -1;
}

// A player held up moves its arms as the one below does: the game links the two models, and each animation the
// holder starts goes on the other's upper body too. That is only so where the holder is this game's own
// player; for a stand-in holding someone it is done here. (Not while the one held ducks or throws a fireball:
// kMdlOwnArms, which the game's own copy minds.) `who`: for the log.
void HeldArms(uint32_t holderMdl, uint32_t heldMdl, Puppet::Arms& arms, int who) {
    if (!InRam(holderMdl) || !InRam(heldMdl)) return;
    const uint32_t anm = Memory::Read32(holderMdl + kMdlAnm), main = Memory::Read32(heldMdl + kMdlAnm);
    if (anm >= 0x200 || main >= 0x200) return;   // (on a Yoshi, or between animations)
    const bool own = (Memory::Read32(heldMdl + kMdlFlags) & kMdlOwnArms) != 0;
    uint32_t body = Memory::Read32(heldMdl + kMdlBodyAnm);
    if (!own && body != anm && (arms.holder != anm || arms.main != main || arms.body != body)) {
        const uint32_t link = Memory::Read32(holderMdl + kMdlLink);
        Memory::Write32(holderMdl + kMdlLink, heldMdl);
        GuestCall call;
        call.c->gpr[3] = holderMdl;
        call.c->fpr[1].d = 4.0;
        call.Run(kFnCopyLinkAnm);
        Memory::Write32(holderMdl + kMdlLink, link);
        body = Memory::Read32(heldMdl + kMdlBodyAnm);
    }
    if ((arms.main != main || arms.body != body) && g.armsLogs++ < 200) {
        OLOG("online: player %d, held up, plays %u, arms %d (%s; the holder plays %u)\n", who, main, static_cast<int>(body),
             own ? "its own" : "as the holder's", anm);
    }
    arms.main = main;
    arms.body = body;
    arms.holder = anm;
    if (own || body != anm || !BanmOk(holderMdl + kMdlBanm) || !BanmOk(heldMdl + kMdlBodyBanm)) return;
    GuestCall at;   // in step with the holder's
    at.c->gpr[3] = holderMdl + kMdlBanm;
    at.Run(kFnBanmGetFrame);
    const double frame = at.c->fpr[1].d;
    GuestCall set;
    set.c->gpr[3] = heldMdl;
    set.c->fpr[1].d = frame;
    set.Run(kFnSetBodyFrame);
}

// Spinning in the air (status 43, 12 too for what looks at both): told in the layer byte, whose upper bits are
// free. A stand-in has the status too, so clouds go off where its player spins through them.
constexpr uint32_t kStSpin = 43, kStSpinCloud = 12;
constexpr uint8_t kLayerSpins = 0x80, kLayerCar = 0x40, kLayerBits = 0x0F;
bool PyStatus(uint32_t player, uint32_t status) {
    return (Memory::Read32(player + kPyStatus + 4 * (status / 32)) & (1u << (status % 32))) != 0;
}
void PosePuppet(int index, uint32_t a) {
    Puppet& pp = g.puppets[index];
    const int server = ServerSlotOfPuppet(index);
    OnlineClient::View view;
    OnlineClient::GetView(view);
    Pose pose;
    if (server < 0 || !PeerPose(view.peers[server], OnlineClient::NowMs(), pose) || pose.s.course != g.course ||
        pose.s.area != g.area || (pose.s.flags & kPsVisible) == 0) {
        HidePuppet(pp);
        return;
    }
    const PlayerState& s = pose.s;
    pp.shown = true;
    pp.dead = (s.flags & kPsDead) != 0;
    // A star on that player: its look here too (the sparkle and the colours, the model's flag 0x200 that the player's
    // setStar/endStar turn on and off: dPyMdlBase_c::onStarEffect). Only the look: the stand-in beats nothing here,
    // their own game does that and tells.
    if (const uint32_t mdl = Memory::Read32(a + 10852); InRam(mdl)) {
        const uint32_t now = Memory::Read32(mdl + 380), want = (s.flags & kPsStar) != 0 ? (now | 0x200u) : (now & ~0x200u);
        if (want != now) {
            Memory::Write32(mdl + 380, want);
            OLOG("online: player %d's star %s: its look here too\n", server + 1, (want & 0x200u) != 0 ? "begins" : "is over");
        }
    }
    PlayPuppetSounds(pp, a, view.peers[server].recent[0].state);
    if (pp.idleState == 0 && InRam(Memory::Read32(a + kPyStateNow))) {   // as it waits, before anything is done to it
        pp.idleState = Memory::Read32(a + kPyStateNow);
        for (int i = 0; i < 6; ++i) pp.idleStatus[i] = Memory::Read32(a + kPyStatus + 4 * i);
    }
    // Its body in the collision list (the player's own execute, which puppets skip, keeps it there):
    // the local player can land on it and ground-pound it.
    // How Yoshi may eat it (dActor_c +0x36D): as this game's own player (the player's execute, which
    // puppets skip, keeps it).
    // On a Yoshi it is not to be eaten (dAcPy_c::setPlayerEatReact leaves 0 for a rider).
    if ((g.resetPuppets & (1u << index)) != 0) {
        g.resetPuppets &= ~(1u << index);
        ResetPuppetState(index);
    }
    if (g_debug && g.eatDiffPuppet == 0 && g.courseFrames % 20 == 0 && Memory::Read32(a + kActEatenBy) == 0) {
        g.eatSnap.resize(0x2C00 / 4);   // as it is before anything eats it
        for (uint32_t i = 0; i < g.eatSnap.size(); ++i) g.eatSnap[i] = Memory::Read32(a + 4 * i);
    }
    if (g.eatDiffPuppet == index && g.courseFrames >= g.eatDiffAt) {
        g.eatDiffPuppet = 0;
        int n = 0;
        for (uint32_t i = 0; i < g.eatSnap.size() && n < 300; ++i) {
            const uint32_t now = Memory::Read32(a + 4 * i);
            if (now != g.eatSnap[i]) {
                ++n;
                OLOG("online: eatdiff +0x%04X %08X -> %08X%s%s%s%s\n", 4 * i, g.eatSnap[i], now, InRam(now) && 4 * i >= 0x1470 && 4 * i < 0x14A0 ? " " : "",
                     InRam(now) && 4 * i >= 0x1470 && 4 * i < 0x14A0 ? StateName(g.eatSnap[i]).c_str() : "",
                     InRam(now) && 4 * i >= 0x1470 && 4 * i < 0x14A0 ? " -> " : "",
                     InRam(now) && 4 * i >= 0x1470 && 4 * i < 0x14A0 ? StateName(now).c_str() : "");
            }
        }
        OLOG("online: eatdiff done (%d words)\n", n);
    }
    if (InRam(g.localPlayer)) Memory::Write8(a + 0x36D, (s.anim & kAnimRide) != 0 ? 0 : Memory::Read8(g.localPlayer + 0x36D));
    for (uint32_t cc : {kPyBodyCc, 4452u, 4616u, 4944u}) {
        if (Memory::Read8(a + cc + kCcEntered) != 0) continue;
        GuestCall call;
        call.c->gpr[3] = a + cc;
        call.Run(kFnCcEntry);
        ODBG("online: puppet %d's cc +%u touches things again\n", index, cc);
    }
    // The squash timer of one landed on (daPlBase_c +932, the player's execute counts it down; while it
    // runs nobody can land on it again): counted down here, as puppets skip that execute.
    if (const uint32_t squash = Memory::Read32(a + 932); squash != 0 && squash < 0x10000) Memory::Write32(a + 932, squash - 1);
    {   // and the squash itself (landed on: squashed, then springing back), as that execute does it
        GuestCall calc;
        calc.c->gpr[3] = a;
        calc.Run(kFnCalcReductionScale);
    }
    if (g.traceProfile == 3 && pp.lastSetY != 0.0f) {   // testing: moved by something else since we placed it
        const float dx = RdF(a + kActPos) - pp.lastSetX, dy = RdF(a + kActPos + 4) - pp.lastSetY;
        if ((std::fabs(dx) > 1.0f || std::fabs(dy) > 1.0f) && g.movedLogs++ < 60) {
            OLOG("online: puppet %d moved by the game %.1f,%.1f since placed (state %s, status %08X %08X %08X, +4104 %08X)\n", index, dx, dy,
                 StateName(Memory::Read32(a + kPyStateNow)).c_str(), Memory::Read32(a + kPyStatus), Memory::Read32(a + kPyStatus + 4),
                 Memory::Read32(a + kPyStatus + 8), Memory::Read32(a + kPyCarriedBy));
        }
    }
    // Held up by another of the others: right over that one's head, not where its own game last said it was
    // (the two arrive apart: it trailed behind, or swung about). Eased up there, and back to its own way after.
    Pose holder;
    const int headOf = index == g.carriedPuppet ? -1 : HolderOf(index, s, view, OnlineClient::NowMs(), holder);
    float baseX = s.pos[0], baseY = s.pos[1];
    if (headOf >= 1) {
        const Puppet& hp = g.puppets[headOf];
        Memory::WriteFloat32(hp.actor + kPyLiftUp, 1.0f);   // (its lift's progress: a stand-in runs none)
        GuestCall call;
        call.c->gpr[3] = hp.actor;
        call.Run(kFnLiftUpOffset);
        const float up = static_cast<float>(call.c->fpr[1].d);
        baseX = holder.s.pos[0] + hp.ease[0];
        baseY = holder.s.pos[1] + hp.ease[1] + (up > 4.0f && up < 80.0f ? up : 28.0f);
        pp.thrownFrames = 0;
    }
    if (headOf != pp.headOf) {
        const float dx = RdF(a + kActPos) - baseX, dy = RdF(a + kActPos + 4) - baseY;
        const bool close = pp.thrownFrames == 0 && index != g.carriedPuppet && std::fabs(dx) < 96.0f && std::fabs(dy) < 96.0f;
        pp.ease[0] = close ? dx : 0.0f;
        pp.ease[1] = close ? dy : 0.0f;
        if (g.headOfLogs++ < 60) {
            if (headOf >= 1) {
                OLOG("online: player %d is held up by player %d: on their head here (%.1f up; by its own word %.1f,%.1f from there)\n",
                     server + 1, ServerSlotOfPuppet(headOf) + 1, baseY - holder.s.pos[1], s.pos[0] - baseX, s.pos[1] - baseY);
            } else {
                OLOG("online: player %d is not held up any more\n", server + 1);
            }
        }
        pp.headOf = headOf;
    }
    Memory::WriteFloat32(a + kActPos, baseX);
    Memory::WriteFloat32(a + kActPos + 4, baseY);
    Memory::WriteFloat32(a + kActPos + 8, s.pos[2]);
    pp.lastSetX = baseX;
    pp.lastSetY = baseY;
    if (index == g.carriedPuppet) {
        HoldCarried();
    } else if (pp.thrownFrames > 0) {
        if ((s.flags & kPsCarried) != 0 && pp.thrownFrames < 90) {
            // Its game has not had the throw yet (half a ping away, then shown a little later): it flies
            // here as the throw set it off (rolled along the ground, as a thrown player does).
            ++pp.thrownFrames;
            pp.simSpeed[1] = std::max(pp.simSpeed[1] - 0.25f, -4.0f);
            pp.simPos[0] += pp.simSpeed[0];
            pp.simPos[1] = std::max(pp.simPos[1] + pp.simSpeed[1], pp.groundY);
            if (pp.simPos[1] <= pp.groundY) pp.simSpeed[0] *= 0.96f;
            Memory::WriteFloat32(a + kActPos, pp.simPos[0]);
            Memory::WriteFloat32(a + kActPos + 4, pp.simPos[1]);
        } else {   // its own game threw it: from here on as reported, the gap eased away
            pp.ease[0] = pp.simPos[0] - s.pos[0];
            pp.ease[1] = pp.simPos[1] - s.pos[1];
            pp.thrownFrames = 0;
            ODBG("online: puppet %d thrown there too: %.1f,%.1f off\n", index, pp.ease[0], pp.ease[1]);
        }
    }
    if (pp.thrownFrames == 0 && (pp.ease[0] != 0.0f || pp.ease[1] != 0.0f)) {
        Memory::WriteFloat32(a + kActPos, baseX + pp.ease[0]);
        Memory::WriteFloat32(a + kActPos + 4, baseY + pp.ease[1]);
        for (float& e : pp.ease) e = std::fabs(e) < 0.5f ? 0.0f : e * 0.85f;
    }
    Memory::WriteFloat32(a + kActSpeed, headOf >= 1 ? holder.s.speed[0] : s.speed[0]);
    Memory::WriteFloat32(a + kActSpeed + 4, headOf >= 1 ? holder.s.speed[1] : s.speed[1]);
    for (int i = 0; i < 3; ++i) Memory::Write16(a + kActAngle + 2 * i, static_cast<uint16_t>(s.rot[i]));
    Memory::Write8(a + kActDirection, s.direction);
    // Power-up form: as the game sets it when a change is done (model, size), without the animation.
    if (s.powerup != pp.lastPowerup && s.powerup <= 7) {
        const uint32_t vt = Memory::Read32(a + 0x60);
        const uint32_t fn = InRam(vt) ? Memory::Read32(vt + kPyVtSetPowerup) : 0;
        if (InRam(fn)) {
            GuestCall call;
            call.c->gpr[3] = a;
            call.c->gpr[4] = s.powerup;
            call.Run(fn);
        }
        ODBG("online: player in puppet %d is now power-up %u\n", index, s.powerup);
        pp.lastPowerup = s.powerup;
    }
    const uint32_t mdl = Memory::Read32(a + kPyMdl);
    if (!InRam(mdl)) return;
    if ((s.anim & kAnimRide) != 0) {   // sitting on a Yoshi: its rider's animations
        const uint32_t ride = s.anim & 0x1FF;
        if (Memory::Read32(mdl + kMdlAnm) != 0xFFFFFFFFu || Memory::Read32(mdl + kMdlRideAnm) != ride) {
            GuestCall call;
            call.c->gpr[3] = mdl;
            call.c->gpr[4] = ride;
            call.c->fpr[1].d = s.animRate;
            call.c->fpr[2].d = 0.0;
            call.c->fpr[3].d = s.animFrame;
            call.Run(kFnSetRideAnm);
        }
    } else if (Memory::Read32(mdl + kMdlAnm) != s.anim) {
        const uint32_t vt = Memory::Read32(mdl);
        const uint32_t setAnm = InRam(vt) ? Memory::Read32(vt + kMdlVtSetAnm) : 0;
        if (InRam(setAnm) && s.anim < 0x200) {
            GuestCall call;
            call.c->gpr[3] = mdl;
            call.c->gpr[4] = s.anim;
            call.c->fpr[1].d = s.animRate;
            call.c->fpr[2].d = 0.0;
            call.c->fpr[3].d = s.animFrame;
            call.Run(setAnm);
        }
    }
    {
        GuestCall play;
        play.c->gpr[3] = a + kPyMdlMng;
        play.Run(kFnMdlMngPlay);
    }
    {
        GuestCall frame;
        frame.c->gpr[3] = mdl;
        frame.c->fpr[1].d = s.animFrame;
        frame.Run(kFnMdlSetFrame);
    }
    // (Told by its game. Not from its upper body's animation: one off a Yoshi can keep an old one, and could
    // not be picked up then.)
    {
        const uint32_t word = a + kPyStatus + 4 * (kStSpin / 32), bit = 1u << (kStSpin % 32), was = Memory::Read32(word);
        const bool spins = (s.layer & kLayerSpins) != 0 && !pp.dead;
        if (spins != ((was & bit) != 0)) Memory::Write32(word, spins ? was | bit : was & ~bit);
    }
    pp.lifting = (s.flags & kPsLifting) != 0 && (s.flags & kPsCarried) == 0;
    pp.placing = (s.autoFlags & kAutoPlacing) != 0;
    pp.ground = (s.autoFlags & kAutoOnGround) != 0;
    pp.riding = (s.anim & kAnimRide) != 0;
    // Held up, by us or by another of the others: its arms go as its holder's do on this screen, except while
    // it plays more than the waiting animation (0): ducking under a ceiling, throwing a fireball.
    const uint32_t holderActor = index == g.carriedPuppet ? g.localPlayer : headOf >= 1 ? g.puppets[headOf].actor : 0;
    const bool held = InRam(holderActor);
    const uint32_t mdlFlags = Memory::Read32(mdl + kMdlFlags);
    const uint32_t heldFlags = held && s.anim != 0 ? mdlFlags | kMdlOwnArms : mdlFlags & ~kMdlOwnArms;
    if (heldFlags != mdlFlags) Memory::Write32(mdl + kMdlFlags, heldFlags);
    if (held && s.anim == 0) {
        HeldArms(Memory::Read32(holderActor + kPyMdl), mdl, pp.arms, server + 1);
    } else if ((s.anim & kAnimRide) == 0 && Memory::Read32(mdl + kMdlAnm) != 0xFFFFFFFFu) {
        // the upper body's own animation (carrying someone: arms up), as there; not on a Yoshi, where
        // the rider's animation is the whole body's (releaseBodyAnm would look up animation -1)
        const uint32_t body = Memory::Read32(mdl + kMdlBodyAnm);
        const bool bodyOn = body != 0xFFFFFFFFu && body != Memory::Read32(mdl + kMdlAnm);
        if (s.bodyAnim < 0x200 && !held) {
            if (!bodyOn || body != s.bodyAnim) {
                GuestCall call;
                call.c->gpr[3] = mdl;
                call.c->gpr[4] = s.bodyAnim;
                call.c->fpr[1].d = 1.0;
                call.c->fpr[2].d = s.bodyFrame;
                call.c->fpr[3].d = 0.0;
                call.Run(kFnSetBodyAnm);
            }
            GuestCall frame;
            frame.c->gpr[3] = mdl;
            frame.c->fpr[1].d = s.bodyFrame;
            frame.Run(kFnSetBodyFrame);
        } else if (bodyOn) {
            GuestCall call;
            call.c->gpr[3] = mdl;
            call.c->fpr[1].d = 0.0;
            call.Run(kFnReleaseBodyAnm);
        }
    }
    if (!held || s.anim != 0) {
        if (held && pp.arms.main != s.anim && g.armsLogs++ < 200) {
            OLOG("online: player %d, held up, plays %u with its own arms\n", server + 1, s.anim);
        }
        pp.arms = Puppet::Arms();
        if (held) pp.arms.main = s.anim;
    }
    if (index == g.carriedBy && InRam(g.localPlayer)) {   // it holds us: our arms, and ducking, by it
        const uint32_t word = a + kPyStatus + 4 * (kStDucksHeld / 32), bit = 1u << (kStDucksHeld % 32);
        const uint32_t was = Memory::Read32(word), now = (s.flags & kPsDucksHeld) != 0 ? was | bit : was & ~bit;
        if (now != was) Memory::Write32(word, now);
        HeldArms(mdl, Memory::Read32(g.localPlayer + kPyMdl), g.ourArms, g.localSlot + 1);
    }
    {
        GuestCall calc;
        calc.c->gpr[3] = a;
        calc.Run(kFnCalcModel);
    }
}

// The course timer is the course's, not each player's: it started when the first player came in. A
// game that came in later (more time left) takes the lowest time another player in the course has.
void SyncTimer(const OnlineClient::View& view) {
    // Players in a demo (daPlBase_c::onDemo: bit `player number` of this mask) stop the course timer
    // (daPyMng_c::update, when the mask changes: stopped while any bit is on). Online only this player's
    // own demo (a pipe, a death) stops it here: the stand-ins wait in a demo state for good, and Yoshis
    // and the others are players to the game too, while the course goes on for everyone else.
    const uint32_t demo = Memory::Read32(kPlayersInDemo);
    uint32_t mask = 0;
    if (InRam(g.localPlayer)) {
        const int8_t no = static_cast<int8_t>(Memory::Read8(g.localPlayer + 909));
        if (no >= 0 && no < 32) mask = demo & (1u << no);
    }
    if (mask != demo) {
        if (g.demoMaskLogs < 10) {
            ++g.demoMaskLogs;
            OLOG("online: demo players %08X -> %08X (only ours stops the course timer)\n", demo, mask);
        }
        Memory::Write32(kPlayersInDemo, mask);
    }
    const uint32_t t = Memory::Read32(kStageTimerPtr);
    if (!InRam(t) || g.cleared) return;
    const uint32_t ours = Memory::Read32(t + 4);
    uint32_t lowest = ours;
    for (int i = 0; i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& p = view.peers[i];
        if (i == view.localSlot || !p.connected || p.samples == 0) continue;
        const PlayerState& st = p.recent[0].state;
        if (st.course != g.course || st.timer == 0) continue;
        if (g.clearedCourse[i] == g.course) continue;   // at the goal: their time goes into their score
        lowest = std::min(lowest, st.timer);
    }
    if (g.traceProfile == 3 && g.courseFrames % 300 == 50) {
        OLOG("online: timer ptr %08X ours %u (start %u), lowest %u | gates %08X %02X %02X stop %02X demo %08X/%08X\n", t,
             ours >> 12, Memory::Read16(t + 8), lowest >> 12, Memory::Read32(0x8042A220u), Memory::Read8(0x80315B9Du),
             Memory::Read8(0x8042A21Fu), Memory::Read8(t + 12), Memory::Read32(kPlayersInDemo),
             Memory::Read32(kPlayersInDemo + 4));
    }
    // Not while our timer stands still (a course start, a restart after time ran out): the game puts it
    // back to the start time every frame then, and the others' time comes over once it runs.
    if (Memory::Read8(t + 12) != 0) return;
    if (ours - lowest > 0x400) {   // a quarter of a step or more behind theirs (the same time shown)
        Memory::Write32(t + 4, lowest);
        if (g.timerLogs++ < 5 || ours - lowest > 0x2000) OLOG("online: course timer %u -> %u (the course's, from the first one in)\n", ours >> 12, lowest >> 12);
    }
}

// ---- local player ----
void ReadLocal(PlayerState& s) {
    s.course = kNoCourse;
    s.character = static_cast<uint8_t>(Memory::Read32(kPlayerType));   // known before the course too
    if (!g.inCourse) return;
    const uint32_t p = GetPlayer(0);
    if (!p || Profile(p) != kProfilePlayer) return;
    s.course = g.course;
    s.area = g.area;
    // The course time, while this player plays (not at the goal, where it goes into the score, nor in a
    // pipe or dying: the timer stands still for us then, not for the others).
    if (const uint32_t t = Memory::Read32(kStageTimerPtr); InRam(t) && !g.cleared && Memory::Read8(t + 12) == 0 &&
                                                           (Memory::Read32(kPlayersInDemo) & 1u) == 0) {
        s.timer = Memory::Read32(t + 4);
    }
    s.flags = kPsVisible | (g.carriedBy != 0 ? kPsCarried : 0) | (g.localDead ? kPsDead : 0) | (g.cleared ? kPsGoal : 0);   // (at the goal: nobody joins next to us)
    if (g.carriedPuppet > 0 && InRam(g.localPlayer) &&
        (Memory::Read32(g.localPlayer + kPyStatus + 4 * (kStDucksHeld / 32)) & (1u << (kStDucksHeld % 32))) != 0) {
        s.flags |= kPsDucksHeld;
    }
    if (InRam(g.localPlayer) && (g.carriedPuppet > 0 || Memory::Read32(g.localPlayer + kPyCarrying) != 0)) s.flags |= kPsLifting;
    if (InRam(g.localPlayer) && Memory::Read32(g.localPlayer + 4208) != 0) s.flags |= kPsStar;   // (daPlBase_c::isStar: frames of it left)
    s.soundCount = g.soundCount;
    for (int i = 0; i < kStateSounds; ++i) { s.sound[i] = g.sounds[i]; s.soundArg[i] = g.soundArgs[i]; }
    s.soundFlags = g.soundHasArg;
    if (InRam(g.localPlayer)) {   // the point its camera follows (dAcPy_c +5420: its lead as it runs, looks up/down)
        s.scroll[0] = RdF(g.localPlayer + kPyScrollPos);
        s.scroll[1] = RdF(g.localPlayer + kPyScrollPos + 4);
    }
    ReadCamera(s.cam);
    s.character = static_cast<uint8_t>(Memory::Read32(kPlayerType));
    s.powerup = static_cast<uint8_t>(Memory::Read32(p + kPyPowerup));
    s.direction = Memory::Read8(p + kActDirection);
    s.layer = Memory::Read8(p + kActLayer) & kLayerBits;
    if (PyStatus(p, kStSpin) || PyStatus(p, kStSpinCloud)) s.layer |= kLayerSpins;
    if (OurCarSeat() != 0) s.layer |= kLayerCar;
    for (int i = 0; i < 3; ++i) s.pos[i] = RdF(p + kActPos + 4 * i);
    s.speed[0] = RdF(p + kActSpeed);
    s.speed[1] = RdF(p + kActSpeed + 4);
    for (int i = 0; i < 3; ++i) s.rot[i] = static_cast<int16_t>(Memory::Read16(p + kActAngle + 2 * i));
    if (const uint32_t car = OurCarSeat(); car != 0) {   // how the car leans and which way its cannon points (SeeToCars)
        s.rot[0] = static_cast<int16_t>(Memory::Read16(car + kActAngle));   // (the player's own turn stays: they look the way they fly)
        s.rot[2] = static_cast<int16_t>(Memory::Read16(car + kActAngle + 4));
        s.direction = Memory::Read8(car + 840);
        if (g.carBumps) for (int i = 0; i < 2; ++i) s.speed[i] = RdF(car + kActSpeed + 4 * i);   // (how hard it hits: CarBumps)
    }
    {
        // A twirl in the air (shaking): the game turns the model by dAcPy_c::getMissSpinAngle on top of the
        // actor's angle (executeLastAll). Sent as part of the angle, so a stand-in turns the same.
        GuestCall spin;
        spin.c->gpr[3] = p;
        const int16_t twirl = static_cast<int16_t>(spin.Run(kFnGetMissSpinAngle) & 0xFFFF);
        s.rot[1] = static_cast<int16_t>(s.rot[1] + twirl);
    }
    const uint32_t mdl = Memory::Read32(p + kPyMdl);
    if (InRam(mdl)) {
        s.anim = static_cast<uint16_t>(Memory::Read32(mdl + kMdlAnm));
        if (Memory::Read32(mdl + kMdlAnm) == 0xFFFFFFFFu && Memory::Read32(mdl + kMdlRideAnm) < 0x200) {
            s.anim = static_cast<uint16_t>(kAnimRide | Memory::Read32(mdl + kMdlRideAnm));   // on a Yoshi
        }
        const uint32_t body = Memory::Read32(mdl + kMdlBodyAnm);
        if (body < 0x200 && body != Memory::Read32(mdl + kMdlAnm)) {   // the upper body plays its own
            s.bodyAnim = static_cast<uint16_t>(body);
            GuestCall bf;
            bf.c->gpr[3] = mdl + kMdlBodyBanm;
            if (BanmOk(bf.c->gpr[3])) bf.Run(kFnBanmGetFrame); else bf.c->fpr[1].d = 0.0;
            s.bodyFrame = static_cast<float>(bf.c->fpr[1].d);
        }
        GuestCall f;
        f.c->gpr[3] = mdl + kMdlBanm;
        if (BanmOk(f.c->gpr[3])) f.Run(kFnBanmGetFrame); else f.c->fpr[1].d = 0.0;
        s.animFrame = static_cast<float>(f.c->fpr[1].d);
        GuestCall r;
        r.c->gpr[3] = mdl + kMdlBanm;
        if (BanmOk(r.c->gpr[3])) r.Run(kFnBanmGetRate); else r.c->fpr[1].d = 0.0;
        s.animRate = static_cast<float>(r.c->fpr[1].d);
    }
}

// ---- world events ----
// A block that was hit bounces as an actor of its own; its tile is gone meanwhile, and put back (brick, coin
// brick, used) as it ends. A hit is played in every game, so there is a bounce in each: only the hitter's may
// say what the tile is after. The others' said it too, once: it came to the hitter in the middle of a bounce,
// the block was solid again under a player ground-pounding it (Down held), was hit again, bounced twice over,
// and so on without end (coins and 1-ups for ever).
constexpr uint16_t kProfileBounce = 59;
constexpr uint32_t kTileGone = 0, kTileUsed = 1, kTileCoinBrick = 3;
constexpr uint32_t kBounceFrames = 90;       // (a bounce is some 15)
constexpr uint8_t kHitByPound = 3;           // a block hit's kind (+12)
constexpr uint32_t kPyKeyHeld = 3748 + 4;    // dAcPy_c's dAcPyKey_c: u16 the buttons held, bit 0 Down
uint32_t TileKey(uint32_t x, uint32_t y) { return ((x & 0xFFF0u) << 16) | (y & 0xFFF0u); }
bool Bouncing(std::unordered_map<uint32_t, Game::Bounce>& bounces, uint32_t tile) {
    auto it = bounces.find(tile);
    if (it == bounces.end()) return false;
    if (g.seq - it->second.seq < kBounceFrames && InRam(it->second.actor) &&
        Memory::Read32(it->second.actor) == it->second.id) return true;
    bounces.erase(it);
    return false;
}
void ApplyTile(const Event& e) {
    if ((e.a >> 24) != g.area) return;   // another area: applied when we get there
    if ((e.c & kTileByBlockHit) == 0 && ((e.a >> 16) & 0xFF) == 0) {
        const uint32_t tile = TileKey(e.b >> 16, e.b & 0xFFFF);
        if (Bouncing(g.ownBounces, tile)) {   // both hit it: not solid again before our own bounce is over
            g.heldTiles[tile] = e;
            if (g.bounceLogs++ < 80) {
                OLOG("online: tile %u,%u -> %u from player %d while our own hit still bounces it: later\n", e.b >> 16,
                     e.b & 0xFFFF, e.c & 0xFFFF, e.slot + 1);
            }
            return;
        }
    }
    if ((e.c & kTileByBlockHit) != 0) {
        // The tile a block hit takes away while its block bounces: the hit was played here too (its own
        // bounce, the block solid all along), so this one is that game's bounce, not ours.
        const float tx = static_cast<float>(e.b >> 16), ty = static_cast<float>(e.b & 0xFFFF);
        for (const auto& h : g.replayedHits) {
            if (g.seq - h.seq < 180 && std::fabs(h.x - tx) < 24.0f && std::fabs(h.y - ty) < 24.0f) return;
        }
    }
    const uint32_t bg = Memory::Read32(kBgInstance);
    if (!InRam(bg)) return;
    GuestCall call;
    call.c->gpr[3] = bg;
    call.c->gpr[4] = e.b >> 16;
    call.c->gpr[5] = e.b & 0xFFFF;
    call.c->gpr[6] = (e.a >> 16) & 0xFF;
    call.c->gpr[7] = e.c & 0xFFFF;
    g.applyingRemote = true;
    call.Run(0x80077860u);
    g.applyingRemote = false;
}

// Our bounce there is over and has put its tile back: used up (or gone) in the other's game, it is so in all.
void SeeToHeldTiles() {
    for (auto it = g.heldTiles.begin(); it != g.heldTiles.end();) {
        if (Bouncing(g.ownBounces, it->first)) { ++it; continue; }
        Event e = it->second;
        it = g.heldTiles.erase(it);
        const uint32_t to = e.c & 0xFFFF;
        if (to != kTileUsed && to != kTileGone) continue;
        ApplyTile(e);
        g.tiles[(static_cast<uint64_t>(e.a) << 32) | e.b] = e;
        g.tileAt[(static_cast<uint64_t>(e.a) << 32) | e.b] = g.seq;
        OnlineClient::SendEvent(e);   // (ours, put back after theirs, is what the others have now)
    }
}

// A coin brick ground-pounded with Down held on goes on giving: hit again as each bounce ends, as long as our
// player sits on it. The game's own hit each time, so its count ends it: a coin a hit for 280 frames from the
// first, the next one uses it up (and gives more after ten).
void SitOnCoinBrick() {
    Game::Sit& sit = g.sit;
    if (!sit.on) return;
    const uint32_t py = g.localPlayer;
    const float left = static_cast<float>(sit.tile >> 16), top = -static_cast<float>(sit.tile & 0xFFFF);
    const auto stop = [&](const char* why) {
        if (g.bounceLogs++ < 300) {
            OLOG("online: sat on the block at %.0f,%.0f: %d hits, %s (tile %u, we at %.1f,%.1f, buttons %04X)\n", left, top,
                 sit.hits, why, sit.now, InRam(py) ? RdF(py + kActPos) : 0.0f, InRam(py) ? RdF(py + kActPos + 4) : 0.0f,
                 InRam(py) ? Memory::Read16(py + kPyKeyHeld) : 0);
        }
        sit.on = false;
    };
    if (!InRam(py) || g.localDead) { stop("gone"); return; }
    if ((Memory::Read16(py + kPyKeyHeld) & 1u) == 0) { stop("Down let go"); return; }
    const float x = RdF(py + kActPos), y = RdF(py + kActPos + 4);
    const bool still = std::fabs(y - sit.lastY) < 0.5f;
    sit.lastY = y;
    if (Bouncing(g.ownBounces, sit.tile) || Bouncing(g.playedBounces, sit.tile)) return;
    if (sit.now != kTileCoinBrick) { stop("used up"); return; }
    const bool there = still && std::fabs(x - (left + 8.0f)) <= 14.0f && std::fabs(y - top) <= 8.0f;
    if (!there && ++sit.off > 30) { stop("got off"); return; }
    if (!there) return;
    sit.off = 0;
    GuestCall call;
    const uint32_t mgr = Memory::Read32(call.c->gpr[13] - 22632);
    if (!InRam(mgr)) return;
    const uint32_t h = call.Scratch(0);
    for (uint32_t i = 0; i < 16; ++i) Memory::Write8(h + i, sit.hit[i]);
    call.c->gpr[3] = mgr;
    call.c->gpr[4] = h;
    const uint32_t was = g.execActor;
    g.execActor = py;
    call.Run(0x800883E0u);   // (Online_BlockHit: the others play it too)
    g.execActor = was;
}

uint64_t ItemKey(int slot, uint32_t number);
void ForgetItem(uint32_t actor);
void ForgetSpriteActor(uint32_t actor);
uint32_t RideYoshi(uint32_t player);
void RegisterYoshi(uint64_t key, uint32_t actor, uint32_t settings);
void YoshiGone(uint32_t actor);
bool NearScreen(float x, float y, float margin);
bool IsScrew(uint32_t actor);
bool MovedByParent(uint32_t actor);
constexpr uint32_t kFnGetMaskedUnit = 0x80077610u;   // dBg_c::GetMaskedUnitNumber(x, y, layer): 0 nothing there

// ---- enemies dropped by a spawner ----
// WAKI_PARABOM (sprite 270) lets parachuting Bob-ombs down for as long as a player is in its range, at random
// places over the screen of the game it runs in: every game had its own. Now, of the players whose screens lie
// over each other the lowest one's game drops them, and each is shared like an enemy of the course: with a key
// of its own (the type's top bit, whose it was; its number for the place) and a spawn flag, from the end of
// the game's table of them (room for 1000 sprites). The others make theirs from the reports of it (SyncEntities).
constexpr uint16_t kProfileParaBomSpawner = 132, kProfileParaBom = 134;
constexpr uint32_t kActorCreateMng = 0x80429D48u;   // dActorCreateMng_c*: its flags at +2016
constexpr uint32_t kParaBomZ = 0x8093BC98u;         // the depth they are dropped at
constexpr uint32_t kParaBomSwayX = 2084;            // what it sways about, coming down
constexpr uint32_t kDropFlags = 64;                 // so many out at once
// Others that let things out, each game its own of them (World 8): pipes with Goombas and Bob-ombs, spiked balls, cheep-cheeps,
// crates and fire from the side. What one makes goes to the others as it is made (kDropTag), and is shared after that.
std::string ProfileName(uint16_t profile);
struct DropKind { uint16_t spawner, child; bool atPlace; };   // atPlace: comes out of the spawner itself, not in from the screen's edge
constexpr DropKind kDropKinds[] = {{132, 134, false}, {138, 51, true}, {138, 133, true}, {295, 89, false}, {295, 342, false},
                                   {389, 388, false}, {366, 539, false}, {279, 280, false},
                                   // Cannons (in pipes, on ships, the turning ones) and what they fire: a ball (347), a Bob-omb (133).
                                   // Each game fired its own by the clock, with nothing between them: a ball in flight was not there
                                   // for a player who came by later, and one stomped in one game flew on in the other. Now each shot
                                   // is one thing in every game, under a key every game works out the same (CannonShotKey).
                                   {545, 347, true}, {546, 347, true}, {547, 347, true}, {548, 347, true}, {546, 133, true},
                                   // A Spike (373) and the ball it throws (374): each game's Spike made its own, rolling its own way.
                                   // Now its runner's ball is the one, and the others' Spikes' balls are that ball (PairRock).
                                   {373, 374, false},
                                   // What other enemies throw and shoot (ThrownBy), all as one kind: which, told with it.
                                   {0, 0, false}};
constexpr int kCannonKindFirst = 8, kCannonKindLast = 12, kSpikeKind = 13, kThrownKind = 14;
bool IsCannonKind(int kind) { return kind >= kCannonKindFirst && kind <= kCannonKindLast; }
bool PairsWithRunner(int kind) { return kind == kSpikeKind || kind == kThrownKind; }
// What an enemy throws or shoots: the Bros' fireballs, boomerangs, hammers and ice balls, a Piranha Plant's fireball, a
// Lakitu's Spiny, Bullet Bills, a fire Chomp's fire, the Koopalings' and Kamek's magic, Bowser Jr.'s fire. Each game's copy
// of the enemy made its own, on its own way: seen in one place here and another there, and gone in one game while it flew
// on in the other. Now the one of the game that runs the enemy is the one (as a Spike's ball: PairRock).
bool IsThrownShot(uint16_t profile) {
    switch (profile) {
        case 106: case 107: case 108: case 115: case 117: case 118: case 127: case 128: case 129: case 130: case 212: case 225:
        case 262: case 263: case 264: case 265: case 266: case 267: case 282: case 283: case 308: case 374:
            return true;
        default: return false;
    }
}
bool ThrownBy(uint16_t thrower, uint16_t child) {
    if (child == 57) return thrower == 83 || thrower == 137 || thrower == 167 || thrower == 402;   // a Spiny: by a Lakitu
    // A big Goomba stepped on: the two it splits into (and theirs). Each game made its own pair, each going its own way.
    if ((thrower == 291 && child == 290) || (thrower == 290 && child == 51)) return true;
    return child != 374 && IsThrownShot(child);
}
// (Not AC_WAKI_KOOPA_FIRE, 260: it uses what it made without a look, and crashes where none is made.)
constexpr uint32_t kProfileSideFire = 280, kFireTarget = 1120;   // Vec3: where it flies to, set once it is made; without it it hangs still
constexpr uint32_t kDropTag = 0xD4090000u;          // kEvShot's b: made by one of these (low byte: its line in the table)
int DropKindOf(uint16_t spawner, uint16_t child) {
    for (size_t i = 0; i < std::size(kDropKinds); ++i) if (kDropKinds[i].spawner == spawner && kDropKinds[i].child == child) return static_cast<int>(i);
    return -1;
}
int DropKindOfKey(uint64_t key) { return static_cast<int>((key >> 35) & 15u); }
bool IsDropKey(uint64_t key) { return (key >> 56) == 0 && ((key >> 32) & 0xFF80u) == 0x8000u; }
int DropSlot(uint64_t key) { return static_cast<int>((key >> 32) & 7u); }

// A spawn flag no sprite of the course has: 0 none.
uint32_t FreeDropFlag() {
    const uint32_t mng = Memory::Read32(kActorCreateMng), stage = Memory::Read32(kStageInstance);
    const uint32_t files = Memory::Read32(0x80429E98u);   // (r13 - 22504)
    if (!InRam(mng) || !InMem(stage) || !InMem(files)) return 0;
    const uint32_t file = files + Memory::Read8(stage + 4622) * 944u;
    for (uint32_t zone = 0; zone < 64; ++zone) {
        const uint32_t count = Memory::Read32(file + zone * 4 + 432), first = Memory::Read32(file + zone * 4 + 688);
        if (count != 0 && count <= 1000 && first <= 1000 && first + count > 1000 - kDropFlags) return 0;   // (a very full course)
    }
    for (uint32_t n = 0; n < kDropFlags; ++n) {
        const uint32_t flag = mng + 2016 + 999 - n;
        if (g.flagToActor.count(flag) == 0) return flag;
    }
    return 0;
}

// `actor`, just dropped here (or made here as another game has it), shared under `key`.
bool ShareDrop(uint64_t key, uint32_t actor) {
    const uint32_t flag = FreeDropFlag();
    if (flag == 0) return false;
    if (auto old = g.flagToKey.find(flag); old != g.flagToKey.end()) g.keyToFlag.erase(old->second);
    Memory::Write8(flag, 1);
    Memory::Write32(actor + kActSpawnFlag, flag);
    g.flagToKey[flag] = key;
    g.flagToActor[flag] = actor;
    g.keyToFlag[key] = flag;
    return true;
}

// Whether another player's game drops them where we are: a lower one's, whose screen lies over half of ours or
// more. (Unless nothing has come from it for a while: it may not be in the spawner's range, or be stuck.)
bool DropsElsewhere() {
    const uint32_t param = Memory::Read32(kBgParameter);
    if (!InRam(param)) return false;
    const float left = RdF(param + 0x38), width = RdF(param + 0x40);
    if (g.seq - g.dropHeldLast > 60) g.dropHeldSince = g.seq;
    for (int i = 0; i < g.localSlot && i < kMaxPlayers; ++i) {
        const Game::SlotScreen& scr = g.slotScreen[i];
        if (!scr.here || !(scr.cam[2] > 1.0f)) continue;
        const float shared = std::min(left + width, scr.cam[0] + scr.cam[2]) - std::max(left, scr.cam[0]);
        if (shared < width * 0.5f) continue;
        if (g.seq - g.dropHeldSince > 360 && (g.dropSeen[i] == 0 || g.seq - g.dropSeen[i] > 360)) continue;
        if (g.seq - g.dropHeldLast > 60 && g.dropLogs++ < 60) {
            OLOG("online: parachute Bob-ombs: player %d's game drops them here\n", i + 1);
        }
        g.dropHeldLast = g.seq;
        return true;
    }
    return false;
}

// The same for the other spawners. Out of a pipe: of the players with it on their screen, the lowest one's game. From the
// side: as above, each kind by itself.
bool DropsElsewhereOf(int kind, uint32_t spawner) {
    const uint32_t param = Memory::Read32(kBgParameter);
    if (!InRam(param) || !InRam(spawner)) return false;
    const float left = RdF(param + 0x38), width = RdF(param + 0x40), x = RdF(spawner + kActPos), y = RdF(spawner + kActPos + 4);
    Game::DropWait& w = g.dropWait[kind];
    if (g.seq - w.last > 60) w.since = g.seq;
    for (int i = 0; i < g.localSlot && i < kMaxPlayers; ++i) {
        const Game::SlotScreen& scr = g.slotScreen[i];
        if (!scr.here || !(scr.cam[2] > 1.0f)) continue;
        if (kDropKinds[kind].atPlace) {
            if (x < scr.cam[0] || x > scr.cam[0] + scr.cam[2] || y > scr.cam[1] || y < scr.cam[1] - scr.cam[3]) continue;
        } else {
            if (std::min(left + width, scr.cam[0] + scr.cam[2]) - std::max(left, scr.cam[0]) < width * 0.5f) continue;
            if (g.seq - w.since > 600 && (w.seen[i] == 0 || g.seq - w.seen[i] > 600)) continue;
        }
        w.last = g.seq;
        return true;
    }
    return false;
}

struct MadeDrop { uint32_t settings = 0, at[3] = {}, angle = 0, layer = 0; uint16_t tag = 0; };
// Which enemy threw it, the same in every game (from its sprite's key; never 0): two Bros side by side each throw, and
// by place alone one's hammer was taken for the other's.
uint16_t ThrowerTag(uint32_t thrower) {
    if (!InRam(thrower)) return 0;
    auto k = g.flagToKey.find(Memory::Read32(thrower + kActSpawnFlag));
    if (k == g.flagToKey.end()) return 0;
    const uint64_t v = k->second * 0x9E3779B97F4A7C15ull;
    const uint16_t tag = static_cast<uint16_t>(v >> 48);
    return tag == 0 ? 1 : tag;
}
bool SameThrower(uint16_t a, uint16_t b) { return a == 0 || b == 0 || a == b; }   // how it was made
// A cannon's shot, under the same key in every game: by which cannon (its sprite's key, or its place) and the course's
// clock as it fires (the same in every game: CannonByClock). The clocks may be a frame or two apart: ShotHere.
uint64_t CannonShotKey(int kind, uint32_t spawner) {
    auto k = g.flagToKey.find(Memory::Read32(spawner + kActSpawnFlag));
    const uint64_t id = k != g.flagToKey.end() ? k->second
                            : static_cast<uint64_t>(static_cast<uint32_t>(static_cast<int>(RdF(spawner + kActPos)) / 32)) << 16 |
                              static_cast<uint16_t>(static_cast<int>(-RdF(spawner + kActPos + 4)) / 32);
    const uint16_t which = static_cast<uint16_t>((id * 0x9E3779B97F4A7C15ull) >> 48);
    return SpriteKey(g.area, static_cast<uint16_t>(0x8000 | kind << 3), which, static_cast<uint16_t>(Memory::Read32(kStageFrames)));
}
bool DropLives(uint64_t key) {
    auto f = g.keyToFlag.find(key);
    return f != g.keyToFlag.end() && g.flagToActor.count(f->second) != 0;
}
// The same shot under a key of a frame or two before or after (here, or gone already): 0 none.
uint64_t ShotHere(uint64_t key, bool ownToo) {
    for (int d : {0, -1, 1, -2, 2}) {
        const uint64_t other = (key & ~0xFFFFull) | static_cast<uint16_t>(static_cast<uint16_t>(key) + d);
        if (!ownToo && g.ownShots.count(other) != 0) continue;
        if (DropLives(other) || g.killed.count(other) != 0) return other;
    }
    return 0;
}
// Ours, made a frame or two off another game's: under the lower key of the two from now on, in both.
void RekeyDrop(uint64_t from, uint64_t to) {
    auto f = g.keyToFlag.find(from);
    if (f == g.keyToFlag.end() || from == to) return;
    const uint32_t flag = f->second;
    g.keyToFlag.erase(f);
    g.keyToFlag[to] = flag;
    g.flagToKey[flag] = to;
    if (auto o = g.entityOwner.find(from); o != g.entityOwner.end()) { g.entityOwner[to] = o->second; g.entityOwner.erase(o); }
    if (g.ownShots.erase(from) != 0) g.ownShots.insert(to);
}
void ShareOwnDrop(uint32_t actor, int kind, const MadeDrop& how, uint64_t fixedKey = 0) {
    // (Numbers go up, also over a restart of the game: the room remembers those that are gone.)
    const uint32_t now = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::system_clock::now().time_since_epoch()).count() / 100);
    if (fixedKey == 0) g.dropNumber = g.dropNumber == 0 ? now : g.dropNumber + 1;
    const uint64_t key = fixedKey != 0 ? fixedKey
                             : SpriteKey(g.area, static_cast<uint16_t>(0x8000 | kind << 3 | g.localSlot), static_cast<uint16_t>(g.dropNumber >> 16),
                                         static_cast<uint16_t>(g.dropNumber));
    if (fixedKey != 0) g.ownShots.insert(key);
    // (Only enemies are followed on: fire flies its way by itself, and is let go off the screen by the game.)
    const bool shared = (PairsWithRunner(kind) || Memory::Read8(actor + kActKind) == kKindEnemy) && ShareDrop(key, actor);
    if (shared) g.entityOwner[key] = g.localSlot;
    else if (kind == 0) return;
    if (shared && PairsWithRunner(kind)) {
        if (g.ownRocks.size() > 48) g.ownRocks.erase(g.ownRocks.begin());
        g.ownRocks.push_back({key, g.localSlot, RdFBits(how.at[0]), RdFBits(how.at[1]), g.seq, Profile(actor), {}, how.tag});
    }
    if (kind != 0) {
        Event e;
        e.type = kEvShot;   // live only (the server passes it on as one)
        e.course = g.course;
        e.a = static_cast<uint32_t>(g.area) << 24 | (how.layer & 0xFF);
        e.b = kDropTag | static_cast<uint32_t>(kind);
        e.c = how.settings;
        e.d = how.at[0];
        e.e = how.at[1];
        e.f = how.at[2];
        e.g = how.angle;
        e.h = static_cast<uint32_t>(key >> 32);
        e.i = static_cast<uint32_t>(key);
        if (kind == kThrownKind) e.j = Profile(actor) | static_cast<uint32_t>(how.tag) << 16;
        if (kDropKinds[kind].child == kProfileSideFire) g.firesToTell.push_back({Memory::Read32(actor), e});   // (FireTick)
        else OnlineClient::SendEvent(e);
        if (shared && kind >= 3 && kDropKinds[kind].child != kProfileSideFire && !IsCannonKind(kind) &&
            (!PairsWithRunner(kind) || LastingShot(Profile(actor)))) {
            if (g_ownDropEvents.size() > 200) g_ownDropEvents.clear();
            g_ownDropEvents[key] = e;
        }
    }
    if (g.dropLogs++ < 60) {
        OLOG("online: %s %012llX let out here at %.0f,%.0f (kind %u%s)\n", ProfileName(Profile(actor)).c_str(), static_cast<unsigned long long>(key),
             RdF(actor + kActPos), RdF(actor + kActPos + 4), Memory::Read8(actor + kActKind), shared ? "" : ", not followed");
    }
}

// Another game's, coming by our screen: made here where it is.
void MakeDrop(uint64_t key, float x, float y, int slot) {
    if (g.traceProfile >= 4 && DropKindOfKey(key) >= 3 && g.seq % 30 == 0) {
        auto f = g.keyToFlag.find(key);
        OLOG("online: test: wanted %012llX at %.0f,%.0f: killed %d, free flag %d, key known %d, actor %d, event %d\n", static_cast<unsigned long long>(key), x, y,
             static_cast<int>(g.killed.count(key)), FreeDropFlag() != 0, f != g.keyToFlag.end(), f != g.keyToFlag.end() && g.flagToActor.count(f->second) != 0,
             static_cast<int>(g_ownDropEvents.count(key)));
    }
    if (g.killed.count(key) != 0 || FreeDropFlag() == 0) return;
    if (auto f = g.keyToFlag.find(key); f != g.keyToFlag.end() && g.flagToActor.count(f->second) != 0) return;
    const int kind = DropKindOfKey(key);
    if (kind != 0 && (kind >= static_cast<int>(std::size(kDropKinds)) || !kDropKinds[kind].atPlace)) {
        // (Those are made as they are let out: ApplyDrop.) Unless it is not here any more, or never was: gone off our
        // screen and back, or we came to it later. Made as its game told it then, where it is now. (A Bullet Bill was
        // in two of four games only for most of its way, 4-15; a thrown thing the same.)
        auto ev = g_ownDropEvents.find(key);
        if (kind <= 0 || kind >= static_cast<int>(std::size(kDropKinds)) || ev == g_ownDropEvents.end()) return;
        for (const Game::RockKey& r : g.rockKeys) if (r.key == key) return;   // (ours is about to throw it: PairRock, ThrownTick)
        const Event& e = ev->second;
        const uint16_t profile = kind == kSpikeKind ? 374 : kind == kThrownKind ? static_cast<uint16_t>(e.j) : kDropKinds[kind].child;
        if (profile == 0 || profile == kProfileSideFire || (PairsWithRunner(kind) && !LastingShot(profile))) return;
        if (auto at = g_madeAgainAt.find(key); at != g_madeAgainAt.end() && g.seq - at->second < 90) return;
        if (g_madeAgainAt.size() > 400) g_madeAgainAt.clear();
        g_madeAgainAt[key] = g.seq;
        GuestCall call;
        const uint32_t pos = call.Scratch(0), ang = call.Scratch(16);
        Memory::WriteFloat32(pos, x);
        Memory::WriteFloat32(pos + 4, y);
        Memory::Write32(pos + 8, e.f);
        Memory::Write16(ang, 0);
        Memory::Write16(ang + 2, static_cast<uint16_t>(e.g >> 16));
        Memory::Write16(ang + 4, static_cast<uint16_t>(e.g));
        call.c->gpr[3] = profile;
        call.c->gpr[4] = e.c;
        call.c->gpr[5] = pos;
        call.c->gpr[6] = e.g != 0 ? ang : 0;
        call.c->gpr[7] = e.a & 0xFF;
        const bool was = g.applyingRemote;
        g.applyingRemote = true;
        const uint32_t actor = call.Run(kFnConstruct);
        g.applyingRemote = was;
        const bool shared = InRam(actor) && ShareDrop(key, actor);
        if (shared) g.entityOwner[key] = slot;
        if (g.traceProfile >= 4 || g.dropLogs++ < 60) {
            OLOG("online: %s %012llX of player %d, not here (any more): made again at %.0f,%.0f%s\n", ProfileName(profile).c_str(),
                 static_cast<unsigned long long>(key), slot + 1, x, y, shared ? "" : " (failed)");
        }
        return;
    }
    if (IsCannonKind(kind)) {
        // (Our own cannon's, a frame or two off: one ball, under the lower key.)
        if (const uint64_t ours = ShotHere(key, true); ours != 0) {
            // (Ours or not: with three games and more, one that has it from another's word under the higher key was
            // left with a ball nobody ran once that other took the lower key: seen with 8 players in 8-1.)
            if (key < ours && DropLives(ours)) {
                RekeyDrop(ours, key);
                if (g.traceProfile >= 4) OLOG("online: cannon shot %012llX here is %012llX from now on (the lower key)\n", static_cast<unsigned long long>(ours), static_cast<unsigned long long>(key));
            }
            return;
        }
    }
    if (kind == kSpikeKind) {   // (our Spike is about to make it: PairRock)
        for (const Game::RockKey& r : g.rockKeys) if (r.key == key && g.seq - r.seq < 90) return;
    }
    GuestCall call;
    const uint32_t pos = call.Scratch(0);
    Memory::WriteFloat32(pos, x);
    Memory::WriteFloat32(pos + 4, y);
    Memory::Write32(pos + 8, Memory::Read32(kParaBomZ));
    call.c->gpr[3] = kDropKinds[kind].child;
    call.c->gpr[4] = 0;
    call.c->gpr[5] = pos;
    call.c->gpr[6] = 0;
    call.c->gpr[7] = 0;
    const bool was = g.applyingRemote;
    g.applyingRemote = true;
    const uint32_t actor = call.Run(kFnConstruct);
    g.applyingRemote = was;
    if (!InRam(actor) || !ShareDrop(key, actor)) return;
    if (g.dropLogs++ < 60) {
        OLOG("online: %s %012llX of player %d here at %.0f,%.0f\n", ProfileName(kDropKinds[kind].child).c_str(), static_cast<unsigned long long>(key),
             slot + 1, x, y);
    }
}

// Let out in another player's game: here too, in the same way.
void ApplyDrop(const Event& e) {
    const size_t kind = e.b & 0xFFu;
    if (kind >= std::size(kDropKinds) || g.tearingDown || !g.inCourse || e.course != g.course || (e.a >> 24) != g.area) return;
    const uint64_t key = static_cast<uint64_t>(e.h) << 32 | e.i;
    if (IsDropKey(key) && kind >= 3 && kDropKinds[kind].child != kProfileSideFire && !IsCannonKind(static_cast<int>(kind)) &&
        (!PairsWithRunner(static_cast<int>(kind)) || static_cast<int>(kind) == kSpikeKind || LastingShot(static_cast<uint16_t>(e.j)))) {   // (for MakeDrop)
        if (g_ownDropEvents.size() > 200) g_ownDropEvents.clear();
        g_ownDropEvents.emplace(key, e);
    }
    if (g.courseFrames < 30) return;
    if (e.slot < OnlineProto::kMaxPlayers) g.dropWait[kind].seen[e.slot] = g.seq;
    if (!IsDropKey(key) || g.killed.count(key) != 0) return;
    if (auto f = g.keyToFlag.find(key); f != g.keyToFlag.end() && g.flagToActor.count(f->second) != 0) return;
    if (IsCannonKind(static_cast<int>(kind))) {
        if (const uint64_t ours = ShotHere(key, true); ours != 0) {   // (our cannon fired it too)
            // (Ours or not: with three games and more, one that has it from another's word under the higher key was
            // left with a ball nobody ran once that other took the lower key: seen with 8 players in 8-1.)
            if (key < ours && DropLives(ours)) {
                RekeyDrop(ours, key);
                if (g.traceProfile >= 4) OLOG("online: cannon shot %012llX here is %012llX from now on (the lower key)\n", static_cast<unsigned long long>(ours), static_cast<unsigned long long>(key));
            }
            return;
        }
    }
    uint16_t child = kDropKinds[kind].child;
    bool split = false;
    if (PairsWithRunner(static_cast<int>(kind))) {
        const uint16_t which = static_cast<int>(kind) == kSpikeKind ? 374 : static_cast<uint16_t>(e.j);
        const uint16_t tag = static_cast<int>(kind) == kSpikeKind ? 0 : static_cast<uint16_t>(e.j >> 16);
        // (A big Goomba's halves: only the game where it was stepped on splits it. Here it is only squashed, as that
        // game says: the halves are made here from its word, unless ours was stepped on as well.)
        split = which == 290 || which == 51;
        child = which;
        // The ball of its runner's Spike. Our Spike makes its own as it throws: that one is this one. (Made before the
        // word of it came: it waits. Not made yet: the key waits for it.)
        float px, py;
        std::memcpy(&px, &e.d, 4);
        std::memcpy(&py, &e.e, 4);
        int best = -1;
        float bestD = 200.0f;
        for (size_t i = 0; i < g.rocksWaiting.size(); ++i) {
            const Game::RockWaiting& w = g.rocksWaiting[i];
            if (g.seq - w.seq > 240 || !InRam(w.actor) || Memory::Read32(w.actor) != w.id || Profile(w.actor) != which || !SameThrower(w.tag, tag)) continue;
            const float d = std::hypot(RdF(w.actor + kActPos) - px, RdF(w.actor + kActPos + 4) - py);
            if (d < bestD) { bestD = d; best = static_cast<int>(i); }
        }
        if (best >= 0) {
            const uint32_t rock = g.rocksWaiting[best].actor;
            g.rocksWaiting.erase(g.rocksWaiting.begin() + best);
            const bool shared = ShareDrop(key, rock);
            if (shared) g.entityOwner[key] = e.slot;
            if (g.traceProfile >= 4 || g.rockLogs++ < 40) OLOG("online: the shot here is player %d's %012llX%s\n", e.slot + 1, static_cast<unsigned long long>(key), shared ? "" : " (not followed)");
        } else {
            // Told of by us as well (each game took the Spike for its own to run): the lower player's is the one.
            for (size_t i = 0; i < g.ownRocks.size(); ++i) {
                const Game::RockKey& o = g.ownRocks[i];
                // (The same throw, made in both games at about the same time: not our one of seconds ago, from before
                // the enemy went over to the other game. That took the other game's next shot for ours: never shown here.)
                if (g.seq - o.seq > 45 || o.profile != which || !DropLives(o.key) || std::hypot(o.x - px, o.y - py) > 96.0f || !SameThrower(o.tag, tag)) continue;
                if (g.traceProfile >= 4) OLOG("online: shot %012llX of player %d is our %012llX as well (%u frames ago)\n", static_cast<unsigned long long>(key), e.slot + 1, static_cast<unsigned long long>(o.key), g.seq - o.seq);
                if (e.slot < g.localSlot) {
                    RekeyDrop(o.key, key);
                    g.entityOwner[key] = e.slot;
                    if (g.traceProfile >= 4 || g.rockLogs++ < 40) OLOG("online: the shot here, told by both: it is player %d's %012llX\n", e.slot + 1, static_cast<unsigned long long>(key));
                }
                g.ownRocks.erase(g.ownRocks.begin() + i);
                return;
            }
            if (!split) {
                if (g.rockKeys.size() > 48) g.rockKeys.erase(g.rockKeys.begin());
                g.rockKeys.push_back({key, e.slot, px, py, g.seq, which, e, tag});
            }
        }
        if (best >= 0 || !split) return;
    }
    GuestCall call;
    const uint32_t pos = call.Scratch(0), ang = call.Scratch(16);
    Memory::Write32(pos, e.d);
    Memory::Write32(pos + 4, e.e);
    Memory::Write32(pos + 8, e.f);
    Memory::Write16(ang, 0);
    Memory::Write16(ang + 2, static_cast<uint16_t>(e.g >> 16));
    Memory::Write16(ang + 4, static_cast<uint16_t>(e.g));
    call.c->gpr[3] = child;
    call.c->gpr[4] = e.c;
    call.c->gpr[5] = pos;
    const bool sideFire = kDropKinds[kind].child == kProfileSideFire;   // (g, j: its target)
    call.c->gpr[6] = e.g != 0 && !sideFire ? ang : 0;
    call.c->gpr[7] = e.a & 0xFF;
    const bool was = g.applyingRemote;
    g.applyingRemote = true;
    const uint32_t actor = call.Run(kFnConstruct);
    g.applyingRemote = was;
    if (!InRam(actor)) return;
    if (sideFire) {
        Memory::Write32(actor + kFireTarget, e.g);
        Memory::Write32(actor + kFireTarget + 4, e.j);
        Memory::Write32(actor + kFireTarget + 8, e.f);
    }
    const bool shared = Memory::Read8(actor + kActKind) == kKindEnemy && ShareDrop(key, actor);
    if (shared) g.entityOwner[key] = e.slot;
    if (g.dropLogs++ < 60) {
        OLOG("online: %s %012llX let out in player %d's game: here too, at %.0f,%.0f%s\n", ProfileName(child).c_str(),
             static_cast<unsigned long long>(key), e.slot + 1, RdF(pos), RdF(pos + 4), shared ? "" : " (not followed)");
    }
}

// A meteor's item bubble (SpriteKey's type 171, at the meteor's place) that floats about in another game and never was
// here: we came in after the meteor was shot. Not while the meteor is still here: it is about to let out its own.
bool IsBubbleKey(uint64_t key) { return (key >> 56) == 0 && ((key >> 32) & 0xFFFFu) == 171u; }
void MakeItemBubble(uint64_t key, float x, float y, int slot) {
    if (g.killed.count(key) != 0 || FreeDropFlag() == 0) return;
    if (auto f = g.keyToFlag.find(key); f != g.keyToFlag.end() && g.flagToActor.count(f->second) != 0) return;
    const uint64_t meteor = SpriteKey(g.area, 183, static_cast<uint16_t>(key >> 16), static_cast<uint16_t>(key));
    if (auto f = g.keyToFlag.find(meteor); f != g.keyToFlag.end()) {
        auto a = g.flagToActor.find(f->second);
        if (a != g.flagToActor.end() && InRam(a->second) && Profile(a->second) == kProfileMeteor) return;
    }
    GuestCall call;
    const uint32_t pos = call.Scratch(0);
    Memory::WriteFloat32(pos, x);
    Memory::WriteFloat32(pos + 4, y);
    Memory::WriteFloat32(pos + 8, 0.0f);
    call.c->gpr[3] = kProfileRevivalBubble;
    call.c->gpr[4] = 0x100;   // (what the meteor asks for)
    call.c->gpr[5] = pos;
    call.c->gpr[6] = 0;
    call.c->gpr[7] = 0;
    g.meteorKey = 0;
    const bool was = g.applyingRemote;
    g.applyingRemote = true;
    const uint32_t actor = call.Run(kFnConstruct);
    g.applyingRemote = was;
    if (!InRam(actor) || !ShareDrop(key, actor)) return;
    g.meteorsOpened.insert(meteor);
    if (g.dropLogs++ < 60) {
        OLOG("online: item bubble %012llX of player %d was missing here: made at %.0f,%.0f\n", static_cast<unsigned long long>(key), slot + 1, x, y);
    }
}

// ---- enemies that went off without being beaten ----
// The game makes such an enemy again when its place comes back on screen. With several players that was at once,
// for the next one to come by, while the first still stood there (a Koopa kicked off their screen came back for
// the other). Now only once no player is left around the place it comes from.
bool IsBoss(uint32_t actor);
bool IsDieState(uint32_t id);
bool IsBlock(uint32_t actor);
bool EachGamesOwn(uint32_t actor);

// Whether a player is around the place of a sprite: it is on their screen, or within one more screen of it any
// way. (Only just off the edge was far too near: one step on, a step back, and the enemy walked at them again;
// or it came back beside a player standing there still.)
bool LoadsPlace(uint64_t key, float left, float top, float width, float height) {
    const float x = static_cast<float>((key >> 16) & 0xFFFF), y = -static_cast<float>(key & 0xFFFF);
    return x > left - width && x < left + 2.0f * width && y < top + height && y > top - 2.0f * height;
}
bool WeLoadPlace(uint64_t key) {
    const uint32_t param = Memory::Read32(kBgParameter);
    return InRam(param) && !g.localDead && LoadsPlace(key, RdF(param + 0x38), RdF(param + 0x3C), RdF(param + 0x40), RdF(param + 0x44));
}
bool AnyoneLoadsPlace(uint64_t key, const OnlineClient::View& view) {
    if (WeLoadPlace(key)) return true;
    for (int i = 0; i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& p = view.peers[i];
        if (i == view.localSlot || !p.connected || p.samples == 0) continue;
        const PlayerState& st = p.recent[0].state;
        if (st.course != g.course || st.area != g.area || (st.flags & kPsDead) != 0) continue;
        const float w = st.cam[2], h = st.cam[3];
        if (w > 1.0f && h > 1.0f && LoadsPlace(key, st.cam[0], st.cam[1], w, h)) return true;
    }
    return false;
}

// The stage's frame count (what skewers, geysers, turning floors... go by) is each game's own, from when it came into the
// area. A game took the count of whoever ran a platform it followed, when that was ahead; the game ahead was to run the
// platform instead. With more than two players the nearest runs it, ahead or not, and nobody told the runner of a count
// further on: two of four games had the skewers of a castle half a beat off (5-25). Every game now says its count every
// second and a half, and every game goes on to the furthest count it hears.
void ClockTick() {
    if (g.seq % 90 != 17 || g.coop || !OthersInCourse()) return;
    Event e;
    e.type = kEvShot;   // live only
    e.course = g.course;
    e.a = static_cast<uint32_t>(g.area) << 24;
    e.b = kClockTag;
    e.c = Memory::Read32(kStageFrames);
    OnlineClient::SendEvent(e);
}
void ApplyClock(const Event& e) {
    if (!g.inCourse || g.coop || g.tearingDown || g.courseFrames < 30 || e.course != g.course || (e.a >> 24) != g.area) return;
    const uint32_t ours = Memory::Read32(kStageFrames), theirs = e.c + 2;   // (on its way a moment)
    if (theirs <= ours + 3 || theirs - ours > 400000u) return;
    Memory::Write32(kStageFrames, theirs);
    static int logs = 0;
    if (theirs > ours + 30 && logs++ < 40) OLOG("online: stage frame count %u -> %u (player %d's, the furthest on)\n", ours, theirs, e.slot + 1);
}

void TellGoneOff(const std::vector<uint64_t>& keys) {
    for (size_t i = 0; i < keys.size(); i += 3) {
        Event e;
        e.type = kEvShot;   // live only (the server passes it on as one)
        e.course = g.course;
        e.a = static_cast<uint32_t>(g.area) << 24;
        e.b = kGoneOffTag;
        uint32_t* const at[3][2] = {{&e.c, &e.d}, {&e.e, &e.f}, {&e.g, &e.h}};   // type (0: none), place
        for (size_t k = 0; k < 3 && i + k < keys.size(); ++k) {
            *at[k][0] = static_cast<uint32_t>(keys[i + k] >> 32) & 0xFFFF;
            *at[k][1] = static_cast<uint32_t>(keys[i + k]);
        }
        OnlineClient::SendEvent(e);
    }
}

// Doors (dAcPy_c::searchDoorActor's four profiles). A player going through one asks it to open (what for,
// at +0x5CC: 1 coming out, 2 going in, 3 to close again; +0x5D4: now), then waits for it to say it is open
// (+0x5D0) and, through, for it to be closed. Its Wait state forgets the asking: put into that by another
// game's copy, the door never opened and the player stood in it for good.
constexpr uint32_t kDoorUse = 0x5CC, kDoorOpened = 0x5D0, kDoorAsked = 0x5D4;
constexpr uint32_t kPyDoorId = 0x100C;      // dAcPy_c: the door it goes through (its base's id)
constexpr uint32_t kPyDemoStep = 0x1458;    // daPlBase_c: how far the demo state is
uint32_t EnemyState(uint32_t actor);
bool IsDoor(uint32_t actor) {
    const uint16_t pr = Profile(actor);
    return pr == 228 || (pr >= 230 && pr <= 232);
}
// Our player's way through a door: 0 not in one, 1 coming out, 2 going in.
int OurDoorDemo() {
    if (!InRam(g.localPlayer)) return 0;
    const std::string state = StateName(Memory::Read32(g.localPlayer + kPyStateNow));
    if (state.find("DemoOutDoor") != std::string::npos) return 1;
    return state.find("DemoInDoor") != std::string::npos ? 2 : 0;
}
// In use by our player (or opening by itself as the area starts, for them to come out of): this game's own.
bool DoorInOurUse(uint32_t door) {
    if (Memory::Read32(door + kDoorUse) != 0) return true;
    if (g.courseFrames < 240 && Memory::Read32(door + kDoorOpened) == 0 &&
        StateName(EnemyState(door)).find("::StateID_Open") != std::string::npos) return true;
    return OurDoorDemo() != 0 && Memory::Read32(g.localPlayer + kPyDoorId) == Memory::Read32(door);
}
// A door another player's game has opening or closing (shown here as it is there) lets nobody else in: the game's
// own check (daEnDoor_c::checkOpenOk) wants it shut, or open for someone coming out. In couch co-op that never comes
// up (everyone goes with the first one through). Here our player may go in all the same: what the door's touch does
// (ccCallback: isDoorDemoEnable, setDoorDemo, +0x5D4 asked), with the door left in the state it is in. It is not
// put back to its start: open already, our player walks in as soon as it is open; closing, it closes and opens.
constexpr uint32_t kDoorStateOpen = 0x80353010u, kDoorStateClose = 0x80353050u;
constexpr uint32_t kFnIsDoorDemoEnable = 0x8013F100u, kFnSetDoorDemo = 0x8013F1C0u;
uint32_t g_joinDoor = 0, g_joinDoorAt = 0;   // the door (its id) our player was let into while it closed, and when
void DoorJoin() {
    if (!InRam(g.localPlayer) || g.localDead || !OthersInCourse()) return;
    // Let in while it closed: shut, it has forgotten that it was asked (its Wait state starts so): asked again, to open
    // for one going in. (Our player stood in the shut door for good.)
    if (g_joinDoor != 0) {
        GuestCall find;
        find.c->gpr[3] = g_joinDoor;
        const uint32_t door = find.Run(kFnSearchBaseById);
        if (!InRam(door) || !IsDoor(door) || g.seq - g_joinDoorAt > 300 || EnemyState(door) == kDoorStateOpen) {
            g_joinDoor = 0;
        } else if (EnemyState(door) != kDoorStateClose && Memory::Read32(door + kDoorUse) == 0) {
            Memory::Write32(door + kDoorUse, 1);
            Memory::Write32(door + kDoorAsked, 1);
            OLOG("online: the door our player was let into is shut now: asked to open for them\n");
        }
    }
    const float px = RdF(g.localPlayer + kActPos), py = RdF(g.localPlayer + kActPos + 4);
    for (const auto& [flag, door] : g.flagToActor) {
        if (!InRam(door) || !IsDoor(door) || Memory::Read32(door + kActSpawnFlag) != flag) continue;
        const float dx = px - RdF(door + kActPos), dy = py - RdF(door + kActPos + 4);
        if (std::fabs(dx) > 40.0f || std::fabs(dy) > 56.0f) continue;
        const uint32_t state = EnemyState(door), use = Memory::Read32(door + kDoorUse);
        if (g.traceProfile == 3 && g.seq % 30 == 0) {
            OLOG("online: test: door %08X at %.0f,%.0f, we are %.0f,%.0f from it: %s, use %u opened %u asked %u\n", door, RdF(door + kActPos),
                 RdF(door + kActPos + 4), dx, dy, StateName(state).c_str(), use, Memory::Read32(door + kDoorOpened), Memory::Read32(door + kDoorAsked));
        }
        if (!((state == kDoorStateOpen && use != 1) || state == kDoorStateClose)) continue;   // (the others: the game's own touch)
        if (std::fabs(dx) > 10.0f || dy < -8.0f || dy > 40.0f) continue;
        GuestCall may;
        may.c->gpr[3] = g.localPlayer;
        if (may.Run(kFnIsDoorDemoEnable) == 0) continue;
        GuestCall go;
        go.c->gpr[3] = g.localPlayer;
        go.c->gpr[4] = door;
        if (go.Run(kFnSetDoorDemo) == 0) continue;
        Memory::Write32(door + kDoorAsked, 1);
        OLOG("online: our player goes into a door another player has %s (use %u): let in, the door as it is\n",
             state == kDoorStateOpen ? "opening" : "closing", use);
        if (state == kDoorStateClose) { g_joinDoor = Memory::Read32(door); g_joinDoorAt = g.seq; }
        return;
    }
}

// Every frame: our player waiting for a door that is shut and not opening: it is asked again.
void DoorTick() {
    const int demo = OurDoorDemo();
    if (demo == 0 || g_joinDoor != 0) DoorJoin();
    uint32_t door = 0;
    if (demo != 0 && Memory::Read32(g.localPlayer + kPyDemoStep) == (demo == 1 ? 0u : 1u)) {
        if (const uint32_t id = Memory::Read32(g.localPlayer + kPyDoorId); id != 0) {
            GuestCall find;
            find.c->gpr[3] = id;
            door = find.Run(kFnSearchBaseById);
        }
    }
    if (!InRam(door) || !IsDoor(door) || Memory::Read32(door + kDoorOpened) != 0 ||
        StateName(EnemyState(door)).find("::StateID_Wait") == std::string::npos) {
        g.doorWait = 0;
        return;
    }
    if (++g.doorWait < 30) return;
    g.doorWait = 0;
    Memory::Write32(door + kDoorUse, static_cast<uint32_t>(demo));
    Memory::Write32(door + kDoorAsked, 1);
    OLOG("online: our player waits in a shut door (going %s): asked to open again\n", demo == 1 ? "out" : "in");
}

// A sprite's actor going, by itself.
void NoteGoneOff(uint64_t key, uint32_t actor) {
    if (!g.active || !g.inCourse || g.coop || g.tearingDown || g.applyingRemote || g.killed.count(key) != 0) return;
    if (Memory::Read8(actor + kActKind) != kKindEnemy || Profile(actor) == kProfileGoalPole || IsBoss(actor) ||
        IsBlock(actor) || IsDoor(actor) || EachGamesOwn(actor)) return;
    OnlineClient::View view;
    OnlineClient::GetView(view);
    if (!AnyoneLoadsPlace(key, view)) return;   // nobody there: back when its place is on a screen again, as ever
    if (g.goneOff.emplace(key, g.seq).second) {
        if (g.goneOffLogs++ < 60) {
            OLOG("online: enemy %012llX (profile %u) went off, not beaten: not back while someone is where it comes from\n",
                 static_cast<unsigned long long>(key), Profile(actor));
        }
        if (WeLoadPlace(key)) {
            TellGoneOff({key});
            g.goneTold[key] = g.seq;
        }
    }
}

// Every frame: forgotten once nobody is there. Told once, and again when another player comes into the area (and
// every ten seconds, should somebody have forgotten it on their own).
void GoneOffTick(const OnlineClient::View& view) {
    if (g.goneOff.empty() || !g.inCourse || g.tearingDown || g.courseFrames < 2) return;
    uint32_t here = 0;
    for (int i = 0; i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& p = view.peers[i];
        if (i != view.localSlot && p.connected && p.samples > 0 && p.recent[0].state.course == g.course &&
            p.recent[0].state.area == g.area) here |= 1u << i;
    }
    if ((here & ~g.goneHeard) != 0) g.goneTold.clear();
    g.goneHeard = here;
    std::vector<uint64_t> tell;
    for (auto it = g.goneOff.begin(); it != g.goneOff.end();) {
        if (!AnyoneLoadsPlace(it->first, view)) {
            if (g.goneOffLogs++ < 60) {
                OLOG("online: enemy %012llX may come back: nobody is where it comes from\n", static_cast<unsigned long long>(it->first));
            }
            g.goneTold.erase(it->first);
            it = g.goneOff.erase(it);
            continue;
        }
        if (WeLoadPlace(it->first)) {
            auto told = g.goneTold.find(it->first);
            if (told == g.goneTold.end() || g.seq - told->second >= 600) {
                g.goneTold[it->first] = g.seq;
                tell.push_back(it->first);
            }
        }
        ++it;
    }
    if (!tell.empty()) TellGoneOff(tell);
}

// Another player's game says so, of enemies whose place is on its player's screen.
bool HeldByUs(uint32_t actor);
bool NearScreen(float x, float y, float margin);
void TakeSpikesRock(uint32_t actor);
void ApplyGoneOff(const Event& e) {
    if (!g.inCourse || g.coop || g.tearingDown || e.course != g.course || (e.a >> 24) != g.area) return;
    const uint32_t words[3][2] = {{e.c, e.d}, {e.e, e.f}, {e.g, e.h}};
    for (const auto& w : words) {
        if (w[0] == 0) continue;
        const uint64_t key = SpriteKey(g.area, static_cast<uint16_t>(w[0]), static_cast<uint16_t>(w[1] >> 16), static_cast<uint16_t>(w[1]));
        if (g.killed.count(key) != 0) continue;
        g.wentAt[key] = OnlineClient::NowMs();
        g.wanted.erase(key);
        if (g.goneOff.count(key) != 0) continue;
        auto f = g.keyToFlag.find(key);
        auto a = f == g.keyToFlag.end() ? g.flagToActor.end() : g.flagToActor.find(f->second);
        if (a != g.flagToActor.end() && InRam(a->second) && Memory::Read32(a->second + kActSpawnFlag) == f->second) {
            // Still here: it goes too if it is out of sight, or we have only just come in (made fresh with the
            // course). In sight, it is going on here: ours then.
            const uint32_t actor = a->second;
            if (HeldByUs(actor) || (g.courseFrames > 240 && NearScreen(RdF(actor + kActPos), RdF(actor + kActPos + 4), 32.0f))) {
                auto own = g.entityOwner.find(key);
                if (own != g.entityOwner.end() && own->second == e.slot) {   // its runner let it go: ours to run
                    ++g.entityGen[key];
                    own->second = g.localSlot;
                    g.genChangedAt[key] = g.seq;
                    g.nearerSince.erase(key);
                    g.entSent.erase(key);
                }
                continue;
            }
            const bool was = g.applyingRemote;
            g.applyingRemote = true;
            TakeSpikesRock(actor);
            ForgetSpriteActor(actor);
            GuestCall call;
            call.c->gpr[3] = actor;
            call.c->gpr[4] = 0;   // (not for good: its place may make it again)
            call.Run(kFnDeleteActor);
            g.applyingRemote = was;
        }
        g.goneOff[key] = g.seq;
        if (g.goneOffLogs++ < 60) {
            OLOG("online: enemy %012llX went off for player %d, who is where it comes from: not here either\n",
                 static_cast<unsigned long long>(key), e.slot + 1);
        }
    }
}

// A course sprite's actor going away (any way): no longer one to simulate, follow or report.
void ForgetSpriteActor(uint32_t actor) {
    if (!InRam(actor)) return;
    g.touchActors.erase(actor);
    g.platformBorn.erase(actor);
    g.platformAhead.erase(actor);
    const uint32_t flag = Memory::Read32(actor + kActSpawnFlag);
    if (!g.bossCheck.empty()) {   // testing: a boss that should be back, going (and from where)
        auto k = g.flagToKey.find(flag);
        if (k != g.flagToKey.end() && g.bossCheck.count(k->second) != 0) {
            OLOG("online: boss %012llX's actor %08X (profile %u) goes at frame %u (deleted from %08X, %s)\n",
                 static_cast<unsigned long long>(k->second), actor, Profile(actor), g.courseFrames, g.deleteCaller,
                 g.applyingRemote ? "by us" : "by the game");
        }
    }
    auto it = g.flagToActor.find(flag);
    if (it != g.flagToActor.end() && it->second == actor) {
        auto k = g.flagToKey.find(flag);
        const uint64_t key = k != g.flagToKey.end() ? k->second : 0;
        if (key != 0 && !IsDropKey(key)) NoteGoneOff(key, actor);
        g.flagToActor.erase(it);
        // (A dropped one has no place to come back to: gone here in any way, it is gone for all.)
        if (IsDropKey(key) && g.active && g.inCourse && !g.tearingDown && !g.applyingRemote) ReportKill(key, "gone", actor);
    }
}

// ---- red coins, together ----
constexpr uint32_t kRedRingWait = 0x80B1A750u, kRedRingKill = 0x80B1A7D0u;   // daEnRedRing_c::StateID_Wait, _Kill (gone through, its time running)
constexpr uint32_t kRedCoinMove = 0x80B1A850u;                               // daEnRedcoin_c::StateID_Move (out, to be taken)
constexpr uint32_t kRedCoinHidden = 0x80B1A810u;                             // daEnRedcoin_c::StateID_Wait (hidden)
uint64_t ReadFlags(uint32_t mng);
void WriteFlag(uint32_t event, bool on);
constexpr uint32_t kRedCoinGet = 0x80B1A890u;                                // daEnRedcoin_c::StateID_GetDemo (taken)
uint32_t EnemyState(uint32_t actor);
// One player through the red ring starts it for everyone; a red coin one player takes is taken by everyone (the coin
// is put on each player, so each game counts it and, at eight, makes its own player's reward). Told as a kill with
// kKillRed, which the server passes on every time and does not keep (the ring comes back when the time runs out).
void SendRed(uint64_t key) {
    Event e;
    if (static_cast<uint16_t>(key >> 32) == kSpriteRedRing) e.c = static_cast<uint32_t>(g.redEvent + 1);   // (its event, if known)
    e.type = kEvKill;
    e.course = g.course;
    e.a = static_cast<uint32_t>(((key >> 48) & 0xFF) << 16 | ((key >> 32) & 0xFFFF));
    e.b = static_cast<uint32_t>(key & 0xFFFFFFFFu);
    e.d = kKillRed;
    OnlineClient::SendEvent(e);
}
void ReportRed(uint64_t key, const char* how) {
    if (static_cast<uint16_t>(key >> 32) == kSpriteRedRing) {
        // (Its actor going is its time running out, not its taking: that is its state, RedTick.)
        if (std::strcmp(how, "gone through") != 0) return;
        g.redStarted = true;
        if (g.redRingHeard != 0 && g.seq - g.redRingHeard < 120) return;   // (gone through here on another player's word)
        g.redTaken.clear();
        OLOG("online: red ring %012llX gone through here: everyone's\n", static_cast<unsigned long long>(key));
    } else {
        if (std::strcmp(how, "deleteRequest") != 0) return;   // (taken: its GetDemo ends in that)
        if (!g.redTaken.insert(key).second) return;   // (theirs first: taken here on their word)
        OLOG("online: red coin %012llX taken here (%s), %u so far: everyone's\n", static_cast<unsigned long long>(key), how,
             static_cast<unsigned>(g.redTaken.size()));
    }
    SendRed(key);
}
void ApplyRed(uint64_t key, int slot, uint32_t event) {
    if (static_cast<uint16_t>(key >> 32) == kSpriteRedRing && event >= 1 && event <= 64) g.redEvent = static_cast<int>(event) - 1;
    uint32_t actor = 0;
    for (const auto& [flag, k] : g.flagToKey) {
        if (k != key) continue;
        auto it = g.flagToActor.find(flag);
        if (it != g.flagToActor.end() && InRam(it->second) && Memory::Read32(it->second + kActSpawnFlag) == flag) actor = it->second;
        break;
    }
    if (static_cast<uint16_t>(key >> 32) == kSpriteRedRing) {
        if (actor != 0 && EnemyState(actor) == kRedRingWait) {
            g.redTaken.clear();
            g.redStarted = true;
            g.redRingHeard = std::max(1u, g.seq);
            g.touchActors[actor] = 600;   // (until it is gone through: TouchTaken)
            OLOG("online: player %d went through the red ring %012llX: ours too\n", slot + 1, static_cast<unsigned long long>(key));
        } else if (g.redStarted) {
            // Ours is under way (they came back into the course and took it again): the coins so far, told again.
            if (g.redResent == 0 || g.seq - g.redResent > 60) {
                g.redResent = std::max(1u, g.seq);
                for (const uint64_t coin : g.redTaken) SendRed(coin);
                OLOG("online: player %d took the red ring, ours is under way: %u coins told again\n", slot + 1, static_cast<unsigned>(g.redTaken.size()));
            }
        } else {
            g.redRingOwed = true;
            g.redRingHeard = std::max(1u, g.seq);
            OLOG("online: player %d took the red ring, not made here yet: taken when it is\n", slot + 1);
        }
        return;
    }
    if (!g.redTaken.insert(key).second) return;
    if (actor != 0) g.touchActors[actor] = 600;   // (until it is taken: TouchTaken)
    OLOG("online: player %d took red coin %012llX (%u so far): %s\n", slot + 1, static_cast<unsigned long long>(key),
         static_cast<unsigned>(g.redTaken.size()), actor != 0 ? "ours too" : "not made here yet, taken when it is");
}

// The red ring, taken by someone in this course: gone for everyone, each player's red coins out.
void TakeRedRing() {
    g.redStarted = true;
    for (const auto& [flag, actor] : g.flagToActor) {
        auto k = g.flagToKey.find(flag);
        if (k == g.flagToKey.end() || static_cast<uint16_t>(k->second >> 32) != kSpriteRedRing || !InRam(actor)) continue;
        if (g.touchActors.count(actor) == 0) {
            g.touchActors[actor] = 40;
            OLOG("online: the red ring is taken here too\n");
        }
    }
}

bool HeldByUs(uint32_t actor);
bool IsBoss(uint32_t actor);
bool IceState(uint32_t id);
uint32_t EnemyState(uint32_t actor);
int BreakIceOf(uint32_t enemy);
bool HeldByUs(uint32_t actor);
bool IceState(uint32_t id);
constexpr uint32_t kBombExplode = 0x80B12C28u;   // daEnBomhei_c::StateID_Explode
bool IsBobomb(uint32_t actor) {
    static std::unordered_map<uint32_t, bool> known;
    const uint32_t state = Memory::Read8(actor + kActKind) == kKindEnemy ? EnemyState(actor) : 0;
    if (state == 0) return false;
    auto it = known.find(state);
    if (it != known.end()) return it->second;
    return known[state] = StateName(state).rfind("daEnBomhei_c::", 0) == 0;
}
// Put an actor into a state, as another game's report does.
void PushState(uint32_t actor, uint32_t state) {
    GuestCall change;
    change.c->gpr[3] = actor + kActStateMgr;
    change.c->gpr[4] = state;
    const bool was = g.applyingRemote;
    const uint32_t pushed = g.pushingState;
    g.applyingRemote = true;
    g.pushingState = actor;
    change.Run(Memory::Read32(Memory::Read32(actor + kActStateMgr) + 24));
    g.pushingState = pushed;
    g.applyingRemote = was;
    g.remoteDrivenAt[Memory::Read32(actor)] = g.seq;
}
// The big switches of Bowser's bridge: each one pressed hurts him, once, and each hurt lets the next one out. So one
// pressed in any game is pressed in all, by the switch itself. (Before, it was only taken away here, or put straight into
// its end: Bowser was not hurt by it, the hurt he had in the other game was not counted, and at the end he had one more
// to take and there was no switch left.)
constexpr uint32_t kBridgeBowserVt = 0x80B7E730u;
constexpr uint32_t kBigSwitchWait = 0x80B15D68u, kBigSwitchPush = 0x80B15DA8u;   // daEnHnswich_c: Wait, PushReserve
bool IsBridgeSwitch(uint32_t actor) {
    if (!InRam(actor) || Profile(actor) != 72) return false;
    for (const auto& [flag, a] : g.flagToActor) {
        if (InRam(a) && Memory::Read32(a + kActSpawnFlag) == flag && Memory::Read32(a + 0x60) == kBridgeBowserVt) return true;
    }
    return false;
}
void PressBridgeSwitch(uint32_t actor, int slot) {
    if (EnemyState(actor) != kBigSwitchWait) return;   // (pressed here too: it goes on by itself)
    PushState(actor, kBigSwitchPush);
    OLOG("online: Bowser's switch at %.0f pressed by player %d: here too\n", RdF(actor + kActPos), slot + 1);
}
// Spikes (daEnGabon_c): the ball in its hands (daGabonRock_c), made as it starts to throw, bound to it till it is
// thrown. Left without its Spike it drops, as when that one is beaten.
constexpr uint32_t kProfileSpike = 373, kProfileSpikeRock = 374;
constexpr uint32_t kSpikeAttack = 0x80B14B20u, kRockBind = 0x80998B50u;
uint32_t SpikesRock(uint32_t spike) {
    const uint32_t id = Memory::Read32(spike + 1584);
    if (id == 0 || id == 0xFFFFFFFFu) return 0;
    GuestCall find;
    find.c->gpr[3] = id;
    const uint32_t rock = find.Run(kFnSearchBaseById);
    return InRam(rock) && Profile(rock) == kProfileSpikeRock && Memory::Read32(rock + 1128) == Memory::Read32(spike) &&
           EnemyState(rock) == kRockBind ? rock : 0;
}
void TakeSpikesRock(uint32_t actor) {
    if (Profile(actor) != kProfileSpike) return;
    const uint32_t rock = SpikesRock(actor);
    if (rock == 0) return;
    const bool was = g.applyingRemote;
    g.applyingRemote = true;
    GuestCall del;
    del.c->gpr[3] = rock;
    del.Run(kFnDeleteRequest);
    g.applyingRemote = was;
}
void ApplyKill(const Event& e) {
    if ((e.a >> 24) == 0xFE) {   // a spawned item, taken
        const uint64_t key = ItemKey(e.a & 0xFF, e.b);
        g.killed.insert(key);
        auto it = g.netItems.find(key);
        if (it == g.netItems.end()) return;
        const uint32_t actor = it->second.actor;
        ForgetItem(actor);
        if (InRam(actor)) {
            GuestCall call;
            call.c->gpr[3] = actor;
            g.applyingRemote = true;
            call.Run(kFnDeleteRequest);
            g.applyingRemote = false;
            if (g.itemWaitLogs++ < 60) OLOG("online: item %u of player %d taken by player %d\n", e.b, (e.a & 0xFF) + 1, e.slot + 1);
        }
        return;
    }
    if ((e.a >> 24) == 0xFD) {   // a Yoshi gone for good
        const uint64_t key = kYoshiKeyTag | (static_cast<uint64_t>(e.a & 0xFF) << 32) | (e.b & 0xFFFFFFu);
        g.killed.insert(key);
        auto it = g.yoshis.find(key);
        if (it == g.yoshis.end()) return;
        const uint32_t actor = it->second;
        if (InRam(actor) && actor != RideYoshi(g.localPlayer)) {
            g.applyingRemote = true;
            YoshiGone(actor);
            GuestCall call;
            call.c->gpr[3] = actor;
            call.Run(kFnDeleteRequest);
            g.applyingRemote = false;
        }
        return;
    }
    const uint64_t key = KeyFromEvent(e);
    const uint16_t keyType = static_cast<uint16_t>(key >> 32);
    if (keyType == kSpriteRedCoin || keyType == kSpriteRedRing) {
        if (g.inCourse && e.course == g.course && e.d == kKillRed) ApplyRed(key, e.slot, e.c);
        return;
    }
    if (e.d == kKillBoss) {
        g.bossKeys.insert(key);
        // A boss beaten in a room we are in now, by a player who is not in it with us: that was the boss
        // before this one (its room emptied, it came back for us). Ours stays.
        if (g.inCourse && static_cast<uint8_t>(key >> 48) == g.area && g.respawned.count(key) != 0) {
            OnlineClient::View view;
            OnlineClient::GetView(view);
            const bool there = e.slot < kMaxPlayers && view.peers[e.slot].connected && view.peers[e.slot].samples > 0 &&
                               view.peers[e.slot].recent[0].state.course == g.course &&
                               view.peers[e.slot].recent[0].state.area == g.area;
            if (!there) {
                OLOG("online: boss %012llX: player %d's old defeat of it, ours stays\n", static_cast<unsigned long long>(key),
                     e.slot + 1);
                return;
            }
        }
    }
    g.killed.insert(key);
    g.deleteWhy = g.respawned.count(key) != 0 ? "beaten in front of us" : "a kill event";
    const uint16_t spriteType = static_cast<uint16_t>(key >> 32);
    for (const auto& [flag, k] : g.flagToKey) {
        if (k != key) continue;
        auto it = g.flagToActor.find(flag);
        if (it == g.flagToActor.end()) break;
        const uint32_t actor = it->second;
        // Still that sprite's actor, and out in the course: take it away for good.
        if (InRam(actor) && Memory::Read32(actor + kActSpawnFlag) == flag && (Memory::Read8(flag) & 1) != 0 &&
            (spriteType == kSpriteRedCoin || spriteType == kSpriteRedRing)) {
            // Red coins (and their ring) count for everyone: this player takes it too.
            g.touchActors[actor] = 40;
            OLOG("online: player %d took red %s %012llX: ours too\n", e.slot + 1,
                 spriteType == kSpriteRedRing ? "ring" : "coin", static_cast<unsigned long long>(key));
            break;
        }
        // A boss: its defeat is what ends the course (the director waits for it), in each game its own. Taken away
        // in the middle of it (both had landed the last hit at once), or before it, the course never ended.
        if (InRam(actor) && Memory::Read32(actor + kActSpawnFlag) == flag && e.d == kKillBoss && g.courseFrames > 30 && IsBoss(actor)) {
            if (BossInDefeat(actor)) {
                OLOG("online: boss %012llX beaten in player %d's game too: its defeat here goes on\n",
                     static_cast<unsigned long long>(key), e.slot + 1);
            } else {
                g.beatenBy[key] = e.slot;   // (DamageTick, once its intro is over)
            }
            break;
        }
        if (InRam(actor) && Memory::Read32(actor + kActSpawnFlag) == flag && (Memory::Read8(flag) & 1) != 0 && g.courseFrames > 30 &&
            IsBridgeSwitch(actor)) {
            PressBridgeSwitch(actor, e.slot);   // (then it goes by itself)
            break;
        }
        // An enemy that died in their game: it dies here the same way (the game's own death: its state, its
        // speed and direction), then goes by itself. Not one just coming into the course (replayed kills).
        // Frozen here (its ice block thrown and broken there, the enemy knocked off): its death would wait for
        // the ice (the Ice state never takes it up), so the block shatters here (daIce_c::breakEffect) and both go.
        if (InRam(actor) && Memory::Read32(actor + kActSpawnFlag) == flag && (Memory::Read8(flag) & 1) != 0 &&
            Memory::Read8(actor + kActKind) == kKindEnemy && IceState(EnemyState(actor)) && !HeldByUs(actor)) {
            g.applyingRemote = true;
            const int blocks = BreakIceOf(actor);
            ForgetSpriteActor(actor);
            GuestCall call;
            call.c->gpr[3] = actor;
            call.c->gpr[4] = 1;
            call.Run(kFnDeleteActor);
            g.applyingRemote = false;
            OLOG("online: enemy %012llX (profile %u) frozen here, gone in player %d's game: its ice (%d) breaks here too\n",
                 static_cast<unsigned long long>(key), Profile(actor), e.slot + 1, blocks);
            break;
        }
        if (InRam(actor) && Memory::Read32(actor + kActSpawnFlag) == flag && (Memory::Read8(flag) & 1) != 0 &&
            e.d == kDeathStateTag && IsDieState(e.c) && EnemyState(actor) != 0 && g.courseFrames > 30 &&
            Memory::Read8(actor + kActKind) == kKindEnemy &&
            (Memory::Read8(actor + kEnDead) == 0 || !InRam(Memory::Read32(actor + kEnDeathState))) && !IsBoss(actor) && !HeldByUs(actor)) {
            if (IsDieState(EnemyState(actor))) break;   // (dying here too)
            const std::string to = StateName(e.c), is = StateName(EnemyState(actor));
            if (to.substr(0, to.find("::")) == is.substr(0, is.find("::"))) {
                GuestCall change;
                change.c->gpr[3] = actor + kActStateMgr;
                change.c->gpr[4] = e.c;
                g.applyingRemote = true;
                change.Run(Memory::Read32(Memory::Read32(actor + kActStateMgr) + 24));
                g.applyingRemote = false;
                OLOG("online: enemy %012llX (profile %u) dies as in player %d's game (%s)\n", static_cast<unsigned long long>(key),
                     Profile(actor), e.slot + 1, to.c_str());
                break;
            }
        }
        if (InRam(actor) && Memory::Read32(actor + kActSpawnFlag) == flag && (Memory::Read8(flag) & 1) != 0 &&
            (e.d & 0xFF000000u) == kDeathTag && InRam(e.c) && g.courseFrames > 30 && Memory::Read8(actor + kActKind) == kKindEnemy &&
            Memory::Read8(actor + kEnDead) == 0 && !IsBoss(actor) && !HeldByUs(actor)) {
            const uint32_t info = actor + kEnDeathInfo;
            Memory::Write32(info, e.e);
            Memory::Write32(info + 4, e.f);
            Memory::Write32(info + 8, e.g);
            Memory::Write32(info + 12, e.h);
            Memory::Write32(info + 16, e.c);
            Memory::Write32(info + 20, e.i);
            Memory::Write32(info + 24, e.j);
            Memory::Write8(info + 28, static_cast<uint8_t>(e.d >> 16));
            // (The player who did it: theirs, their stand-in's number here.)
            const int by = PuppetNumber(PuppetOfSlot(e.slot));
            Memory::Write8(info + 29, by >= 0 && by < 4 ? static_cast<uint8_t>(by) : (InRam(g.localPlayer) ? Memory::Read8(g.localPlayer + kPyNumber) : 0));
            Memory::Write8(actor + kEnDeathAsked, 1);
            ODBG("online: enemy %012llX dies here as in player %d's game (state %s)\n", static_cast<unsigned long long>(key),
                 e.slot + 1, StateName(e.c).c_str());
            break;
        }
        // A Bob-omb that went off there: goes off here too, not just away (one going off already is left to it).
        if (InRam(actor) && Memory::Read32(actor + kActSpawnFlag) == flag && (Memory::Read8(flag) & 1) != 0 && IsBobomb(actor) &&
            g.courseFrames > 30 && (EnemyState(actor) == kBombExplode || e.d == kDeathBombTag) && !IceState(EnemyState(actor))) {
            if (EnemyState(actor) != kBombExplode) {
                if (HeldByUs(actor)) {
                    GuestCall drop;
                    drop.c->gpr[3] = g.localPlayer;
                    drop.Run(kFnReleaseCarryActor);
                }
                PushState(actor, kBombExplode);
            }
            break;
        }
        if (InRam(actor) && Memory::Read32(actor + kActSpawnFlag) == flag && (Memory::Read8(flag) & 1) != 0) {
            TakeSpikesRock(actor);
            ForgetSpriteActor(actor);
            GuestCall call;
            call.c->gpr[3] = actor;
            call.c->gpr[4] = 1;
            g.applyingRemote = true;
            call.Run(kFnDeleteActor);
            g.applyingRemote = false;
            ODBG("online: removed sprite %08X (actor %08X) taken by player %d\n", static_cast<uint32_t>(key), actor, e.slot + 1);
        }
        break;
    }
}

uint64_t ReadFlags(uint32_t mng) {
    return (static_cast<uint64_t>(Memory::Read32(mng)) << 32) | Memory::Read32(mng + 4);
}

void WriteFlag(uint32_t event, bool on) {
    const uint32_t mng = Memory::Read32(kSwitchInstance);
    if (!InRam(mng) || event >= 64) return;
    uint64_t v = ReadFlags(mng);
    v = on ? (v | (1ull << event)) : (v & ~(1ull << event));
    Memory::Write32(mng, static_cast<uint32_t>(v >> 32));
    Memory::Write32(mng + 4, static_cast<uint32_t>(v));
    g.lastFlags = v;   // ours by the room's word: not news to send back
}

// Event flags (switches, triggers): the changes this game makes go to the room, the room's come in.
void SyncFlags() {
    const uint32_t mng = Memory::Read32(kSwitchInstance);
    if (!InRam(mng)) return;
    if (g.arena > 0 && g.arenaSet > 0 && g.arenaSet <= 64 && g.localSlot == 0 && g.courseFrames >= 600 && g.courseFrames % 300 == 0) {   // testing
        const uint64_t v = ReadFlags(mng) ^ (1ull << (g.arenaSet - 1));
        Memory::Write32(mng, static_cast<uint32_t>(v >> 32));
        Memory::Write32(mng + 4, static_cast<uint32_t>(v));
    }
    const uint64_t now = ReadFlags(mng);
    if (g.courseFrames <= 30) {   // the area setting itself up
        g.lastFlags = now;
        if (g.courseFrames == 30) {
            for (const auto& [key, on] : g.flags) {
                if ((key >> 8) == g.area) WriteFlag(key & 0xFF, on != 0);
            }
        }
        return;
    }
    if (g.arena > 0 && now != g.lastFlags) OLOG("online: arena: events %016llX -> %016llX at frame %u\n", static_cast<unsigned long long>(g.lastFlags), static_cast<unsigned long long>(now), g.courseFrames);
    const uint64_t changed = (now ^ g.lastFlags) & ~g.momentary;   // (those each game sees to itself: RunIfSwitch)
    g.lastFlags = now;
    if (changed == 0) return;
    for (uint32_t bit = 0; bit < 64; ++bit) {
        if ((changed & (1ull << bit)) == 0) continue;
        Event e;
        e.type = kEvFlag;
        e.course = g.course;
        e.a = (static_cast<uint32_t>(g.area) << 8) | bit;
        e.b = (now >> bit) & 1;
        g.flags[e.a] = e.b;
        OnlineClient::SendEvent(e);
        ODBG("online: event %u %s\n", bit + 1, e.b ? "on" : "off");
    }
}

void ApplyMidway(const Event& e) {
    if (g.haveMidway) return;
    const uint32_t info = Memory::Read32(kInfoInstance);
    if (!InRam(info)) return;
    g.haveMidway = true;
    // setCyuukanData keeps the area it is called in (dScStage_c +0x120E) with the midway's entrance, and
    // the start position worked out in that area: the midway's own area, not the one we are in (another
    // area of the course, or not there yet), or the restart at it would be at that entrance of the wrong
    // area (out of the course: a death on every restart).
    const uint32_t stage = Memory::Read32(kStageInstance);
    const uint8_t midwayArea = static_cast<uint8_t>(e.a >> 24);
    const uint8_t ourArea = InRam(stage) ? Memory::Read8(stage + 0x120E) : 0;
    if (InRam(stage)) Memory::Write8(stage + 0x120E, midwayArea);
    GuestCall call;
    call.c->gpr[3] = info + 8;          // dInfo_c's dCyuukan_c
    call.c->gpr[4] = e.a & 0xFF;        // as the midway flag passes them, for our player 1
    call.c->gpr[5] = (e.a >> 8) & 0xFF;
    call.c->gpr[6] = 0;
    call.c->gpr[7] = (e.a >> 16) & 0xFF;
    g.applyingRemote = true;
    call.Run(0x8008EF30u);
    g.applyingRemote = false;
    if (InRam(stage)) Memory::Write8(stage + 0x120E, ourArea);
    OLOG("online: player %d took the midway point (area %u, entrance %u): it is yours too\n", e.slot + 1,
         midwayArea + 1u, (e.a >> 8) & 0xFF);
}

long long WallMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

constexpr uint64_t kItemKeyTag = 0xFEull << 56;
uint64_t ItemKey(int slot, uint32_t number) {
    return kItemKeyTag | (static_cast<uint64_t>(slot & 0xFF) << 32) | (number & 0xFFFFFFu);
}
bool IsItemKey(uint64_t key) { return (key >> 56) == 0xFE; }

// The players in this course right now (this one included): connected, and heard from lately.
int PlayersInCourse(const OnlineClient::View& view) {
    int n = 1;
    const double now = OnlineClient::NowMs();
    for (int i = 0; i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& p = view.peers[i];
        if (i == view.localSlot || !p.connected || p.samples == 0) continue;
        if (p.recent[0].state.course == g.course && now - p.recent[0].arrivedMs < 3000.0) ++n;
    }
    return n;
}

void ForgetItem(uint32_t actor) {
    auto it = g.actorToNet.find(actor);
    if (it == g.actorToNet.end()) return;
    g.netItems.erase(it->second);
    g.actorToNet.erase(it);
}

// An item of ours / the others' gone here: collected near this player, or (ours) gone any way.
void ItemGone(uint32_t actor, bool scrolledOut) {
    auto it = g.actorToNet.find(actor);
    if (it == g.actorToNet.end()) return;
    const uint64_t key = it->second;
    const int owner = g.netItems[key].owner;
    const uint32_t born = g.netItems[key].born;
    const uint16_t profile = g.netItems[key].profile;
    ForgetItem(actor);
    if (g.applyingRemote || g.tearingDown || !g.inCourse) return;
    if (profile == kProfileYoshiEgg) {   // hatched: every game hatches its own copy (the same Yoshi)
        // Remembered, also with an item in it and no Yoshi: its runner, behind us, still tells of the egg for a
        // moment, and MakeLateItem made it again: a second item out of it.
        if (!scrolledOut) g.hatched.insert(kYoshiKeyTag | (key & 0x00FFFFFFFFFFFFFFull));
        return;
    }
    bool tell = owner == g.localSlot;
    if (!tell && !scrolledOut && InRam(g.localPlayer)) {
        // Collected here: it vanished touching this player. Also the moment it comes out (a player
        // standing on its block takes it at once): the others' copies must go, or both have it.
        const float dx = RdF(actor + kActPos) - RdF(g.localPlayer + kActPos);
        const float dy = RdF(actor + kActPos + 4) - RdF(g.localPlayer + kActPos + 4);
        const uint32_t age = g.seq - born;
        tell = std::fabs(dx) < 48.0f && dy > -48.0f && dy < 64.0f;
        ODBG("online: item of player %d gone here after %u frames, %.0f,%.0f from us: %s\n", owner + 1, age, dx, dy,
             tell ? "collected" : "just gone");
    }
    if (!tell || !g.killed.insert(key).second) return;
    Event e;
    e.type = kEvKill;
    e.course = g.course;
    e.a = 0xFE000000u | static_cast<uint32_t>((key >> 32) & 0xFF);
    e.b = static_cast<uint32_t>(key & 0xFFFFFFu);
    OnlineClient::SendEvent(e);
    ODBG("online: item %u of player %d gone (%s)\n", e.b, owner + 1, owner == g.localSlot ? "ours" : "collected");
}

// Somebody's item came out: the same one here.
// Two players hit the same block at once, each in their own game (before either heard of the other's
// hit): each block gives its items (for every player in the course), so there would be two of each. The
// lower player's items are the ones: the other game's copies of the same kind, out of the same spot a
// moment ago, go. Returns whether an item of `slot`'s, of `profile`, out at sx,sy stays.
bool BlockRace(int slot, uint16_t profile, float sx, float sy) {
    bool stays = true;
    std::vector<uint32_t> beaten;
    for (const auto& [k, item] : g.netItems) {
        if (item.owner == slot || item.profile != profile || g.seq - item.born > 120) continue;
        if (std::fabs(item.sx - sx) > 8.0f || std::fabs(item.sy - sy) > 24.0f) continue;   // (the next block is 16 away)
        if (item.owner < slot) stays = false;
        else beaten.push_back(item.actor);
    }
    if (!stays) {
        OLOG("online: block race: player %d's item (profile %u) at %.0f,%.0f goes, a lower player's came out there too\n",
             slot + 1, profile, sx, sy);
        return false;
    }
    for (const uint32_t actor : beaten) {
        auto it = g.actorToNet.find(actor);
        if (it != g.actorToNet.end()) g.killed.insert(it->second);
        OLOG("online: block race: player %d's item (profile %u) at %.0f,%.0f stays, the copy here of a higher player's goes\n",
             slot + 1, profile, sx, sy);
        if (InRam(actor)) {
            GuestCall call;
            call.c->gpr[3] = actor;
            call.c->gpr[4] = 1;
            g.applyingRemote = true;
            call.Run(kFnDeleteActor);
            g.applyingRemote = false;
        }
        ForgetItem(actor);
    }
    return true;
}

// A Yoshi egg's colour: picked at random as it is made (Newer: dGameCom::rndInt(10)), its Yoshi's too. Each game's
// copy had one of its own, and its Yoshi was made again in the other's. The one it came out for tells its number.
constexpr uint32_t kEggColour = 1528;
constexpr uint32_t kFnRndInt = 0x800B2EE0u;   // dGameCom::rndInt(n), its seed at r13 - 22332
void ApplySpawn(const Event& e) {
    if (g.tearingDown) return;
    if (!g.inCourse || e.course != g.course || (e.a >> 24) != g.area || g.courseFrames <= 30) return;
    const uint64_t key = ItemKey(e.slot, e.a & 0xFFFFFF);
    if (g.netItems.count(key) != 0 || g.killed.count(key) != 0) return;
    float sx, sy;
    std::memcpy(&sx, &e.d, 4);
    std::memcpy(&sy, &e.e, 4);
    if (!BlockRace(e.slot, static_cast<uint16_t>(e.b >> 16), sx, sy)) {   // ours came out of it first
        g.killed.insert(key);
        return;
    }
    GuestCall call;
    const uint32_t pos = call.Scratch(0), ang = call.Scratch(16);
    Memory::Write32(pos, e.d);
    Memory::Write32(pos + 4, e.e);
    Memory::WriteFloat32(pos + 8, InRam(g.localPlayer) ? RdF(g.localPlayer + kActPos + 8) : 0.0f);
    Memory::Write16(ang, 0); Memory::Write16(ang + 2, 0); Memory::Write16(ang + 4, 0);
    call.c->gpr[3] = e.b >> 16;
    call.c->gpr[4] = e.c;
    call.c->gpr[5] = pos;
    call.c->gpr[6] = ang;
    call.c->gpr[7] = e.b & 0xFF;
    const uint32_t seedAt = call.c->gpr[13] - 22332, seedWas = Memory::Read32(seedAt);
    const bool egg = (e.b >> 16) == kProfileYoshiEgg && e.f >= 1 && e.f <= 10;
    if (egg) {   // the random number to come made theirs, for this egg only
        for (uint32_t n = 1; n < 400; ++n) {   // (far apart: seeds near each other all give the same)
            const uint32_t seed = n * 0x9E3779B1u;
            Memory::Write32(seedAt, seed);
            GuestCall rnd;
            rnd.c->gpr[3] = 10;
            if (rnd.Run(kFnRndInt) == e.f - 1) { Memory::Write32(seedAt, seed); break; }
        }
    }
    g.applyingRemote = true;
    const uint32_t actor = call.Run(kFnConstruct);
    g.applyingRemote = false;
    if (egg) {
        Memory::Write32(seedAt, seedWas);
        if (InRam(actor)) {
            OLOG("online: player %d's Yoshi egg here, colour %u (theirs %u)\n", e.slot + 1,
                 Memory::Read32(actor + kEggColour), e.f - 1);
            Memory::Write32(actor + kEggColour, e.f - 1);
        }
    }
    if (!InRam(actor)) return;
    g.netItems[key] = {actor, e.slot, g.seq, static_cast<uint16_t>(e.b >> 16), sx, sy};
    g.actorToNet[actor] = key;
    ++g.gotItems;
    ODBG("online: item %u of player %d appears here (profile %u, settings %08X)\n", e.a & 0xFFFFFF, e.slot + 1, e.b >> 16, e.c);
}

// An item out in its runner's game that is not here (we were in another area, or came in later): made where it
// is now, once that is by our screen. Not again at once: gone here off the screen, it may be on its way back.
bool NearScreen(float x, float y, float margin);
bool MakeLateItem(const OnlineClient::RemoteEntity& r) {
    if (g.tearingDown || g.courseFrames <= 30 || g.killed.count(r.state.key) != 0) return false;
    auto s = g.spawns.find(r.state.key);
    if (s == g.spawns.end() || s->second.slot != r.slot || (s->second.a >> 24) != g.area) return false;
    if ((s->second.b >> 16) == kProfileYoshiEgg) {
        // Hatched here already, a moment before it did there: made again it would hatch a second Yoshi.
        const uint64_t yk = kYoshiKeyTag | (r.state.key & 0x00FFFFFFFFFFFFFFull);
        // (Nor when that Yoshi is away for the moment: made again in its own colour, off the screen.)
        if (g.yoshis.count(yk) != 0 || g.killed.count(yk) != 0 || g.hatched.count(yk) != 0) return false;
    }
    if (!NearScreen(r.state.pos[0], r.state.pos[1], 32.0f)) return false;
    auto at = g.lateItemAt.find(r.state.key);
    if (at != g.lateItemAt.end() && g.seq - at->second < 120) return false;
    g.lateItemAt[r.state.key] = g.seq;
    Event e = s->second;
    std::memcpy(&e.d, &r.state.pos[0], 4);
    std::memcpy(&e.e, &r.state.pos[1], 4);
    ApplySpawn(e);
    if (g.netItems.count(r.state.key) == 0) return false;
    if (g.usedLogs++ < 60) {
        OLOG("online: item %u of player %d was out before we came: here now at %.0f,%.0f (profile %u)\n", e.a & 0xFFFFFF,
             e.slot + 1, r.state.pos[0], r.state.pos[1], e.b >> 16);
    }
    return true;
}

// ---- blocks used up ----
// ? blocks, bricks with something in them, hidden blocks (daEnObjBlock_c) and others look themselves up as they
// are made in a list of the course's used ones (dObjBlockMng_c). Each game has its own: one hit while we were
// in another area, or before we came, was new again here. The list is one for all: every use goes to the
// others (the server keeps it), and one used stays used while the course is played.
constexpr uint32_t kObjBlockExecute = 0x80A76650u;      // daEnObjBlock_c::execute (its vtable's +0x20)
constexpr uint32_t kObjBlockWait = 0x80B19570u, kObjBlockHitWait = 0x80B195B0u;   // StateID_Wait, _HitWait
constexpr uint32_t kObjBlockKind = 2124, kObjBlockHidden = 1, kObjBlockUsed = 3;
constexpr uint32_t kObjBlockHome = 2076;                // mVec3: where it was made, as the list has it
constexpr uint32_t kFnObjBlockHiddenHit = 0x80A76CC0u;
bool IsObjBlock(uint32_t actor) {
    const uint32_t vt = InRam(actor) ? Memory::Read32(actor + 0x60) : 0;
    return InRam(vt) && Memory::Read32(vt + 0x20) == kObjBlockExecute;
}
// The block actors that keep themselves in the course's list of used ones: daEnObjBlock_c (? and brick blocks put as
// sprites), and three more that do all of it the same way with their fields elsewhere: daEnBlockHatenaPlayer_c (the
// block whose item goes by the number of players: 1-1's, 1-3's...), daEnBlockAngle_c (the tilting one) and
// daEnBlockWater_c. Only the first was known here: one of the others, used in another game before we came into the
// course (or come back into it), was a ? block again here for good.
struct BlockKind {
    uint32_t execute;          // its execute (the vtable's +0x20): which class
    uint32_t home, kind;       // mVec3 where it was made, as the list has it; what it is (2: a brick, 3: used)
    uint32_t wait, hitWait;    // StateID_Wait, StateID_HitWait
    uint32_t calls;            // its three callbacks (foot, head, wall), as its collider at +1396 has them too
    uint32_t wallUsed;         // the wall one of a used block (its own end of a bounce: 0x809C3A20, 0x809C1230, 0x809C75A0)
};
constexpr BlockKind kBlockKinds[] = {
    {kObjBlockExecute, kObjBlockHome, kObjBlockKind, kObjBlockWait, kObjBlockHitWait, 1744, 0},
    {0x809C3310u, 1772, 1788, 0x80B127A8u, 0x80B127E8u, 1748, 0},            // daEnBlockHatenaPlayer_c
    {0x809C0C50u, 1772, 1796, 0x80B12658u, 0x80B126D8u, 1748, 0x80021100u},  // daEnBlockAngle_c
    {0x809C7030u, 1772, 1796, 0x80B12968u, 0x80B129A8u, 1748, 0x80021100u},  // daEnBlockWater_c
};
const BlockKind* BlockKindOf(uint32_t actor) {
    const uint32_t vt = InRam(actor) ? Memory::Read32(actor + 0x60) : 0;
    if (!InRam(vt)) return nullptr;
    const uint32_t execute = Memory::Read32(vt + 0x20);
    for (const BlockKind& k : kBlockKinds) if (k.execute == execute) return &k;
    return nullptr;
}
uint64_t BlockKey(uint8_t area, float x, float y) {
    return (static_cast<uint64_t>(area) << 32) | (static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int>(x))) << 16) |
           static_cast<uint16_t>(static_cast<int>(-y));
}
// What the list answers for one just used that way (set_objblock_check's 4th argument).
uint8_t UsedAnswer(uint32_t how) { return how == 1 ? 3 : how == 2 ? 4 : how == 3 ? 5 : 1; }

// As the end of its bounce leaves a used one (0x80A770E0): the used tile, solid for all, nothing more to hit.
void LookUsed(uint32_t actor) {
    const BlockKind* k = BlockKindOf(actor);
    if (k == nullptr || Memory::Read32(actor + k->kind) == kObjBlockUsed) return;
    Memory::Write32(actor + k->kind, kObjBlockUsed);
    Memory::Write16(actor + 1696, 50);
    const bool obj = k->execute == kObjBlockExecute;
    for (const uint32_t at : {k->calls, 1396u}) {
        Memory::Write32(actor + at, obj ? 0x80021140u : 0u);
        Memory::Write32(actor + at + 4, obj ? 0x80021150u : 0u);
        Memory::Write32(actor + at + 8, obj ? 0x80021160u : k->wallUsed);
    }
    const uint32_t bits = Memory::Read32(actor + 1540);
    Memory::Write32(actor + 1540, bits & ((bits & 512u) != 0 ? ~512u : ~128u));
}

void BlockUsedThere(const Event& e) {
    float x, y;
    std::memcpy(&x, &e.c, 4);
    std::memcpy(&y, &e.d, 4);
    if (!std::isfinite(x) || !std::isfinite(y) || std::fabs(x) > 60000.0f || std::fabs(y) > 60000.0f) return;
    const uint64_t key = BlockKey(static_cast<uint8_t>(e.a >> 24), x, y);
    g.usedBlocks[key] = UsedAnswer((e.a >> 16) & 0xFF);
    g.usedAt[key] = g.seq;
    // Seen to at once (one in its bounce: when that is over). It waited 1.5 s for the bounce to come by the block's
    // state, which only comes when the one who hit it runs the block: hit by the other player, it stayed a ? block
    // here all that time and gave its item again to whoever hit it then (1-1's second power-up block, hit twice).
    if (UsedAnswer((e.a >> 16) & 0xFF) == 1) g.pendingUsed.push_back({key, g.seq + (e.j == 1 ? 0u : 2u)});
}

// Blocks another game told of, made here before we heard (or whose bounce never got here): used here too.
void SeeToUsedBlocks() {
    if (g.pendingUsed.empty() || g.courseFrames < 5 || g.coop || g.offline) return;
    std::vector<uint32_t> blocks;
    for (const auto& [flag, actor] : g.flagToActor) {
        if (BlockKindOf(actor) != nullptr && Memory::Read32(actor + kActSpawnFlag) == flag) blocks.push_back(actor);
    }
    std::vector<Game::PendingUsed> later;
    const std::vector<Game::PendingUsed> now = std::move(g.pendingUsed);
    g.pendingUsed.clear();
    for (const Game::PendingUsed& p : now) {
        for (const uint32_t actor : blocks) {
            const BlockKind& bk = *BlockKindOf(actor);
            if (BlockKey(g.area, RdF(actor + bk.home), RdF(actor + bk.home + 4)) != p.key) continue;
            const uint32_t kind = Memory::Read32(actor + bk.kind);
            if (kind == kObjBlockUsed) break;
            if (kind == kObjBlockHidden && IsObjBlock(actor)) {   // shown as its own hit does it (what comes out is the other game's)
                Memory::Write16(actor + 1636, 0);
                Memory::Write16(actor + 1634, 1);
                Memory::Write8(actor + 1676, 0);
                g.remoteDrivenAt[Memory::Read32(actor)] = g.seq;
                const uint32_t was = g.execActor;
                g.execActor = actor;
                g.revealing = true;
                GuestCall call;
                call.c->gpr[3] = actor;
                call.Run(kFnObjBlockHiddenHit);
                g.revealing = false;
                g.execActor = was;
            } else if (static_cast<int32_t>(g.seq - p.due) < 0 || (EnemyState(actor) != bk.wait && EnemyState(actor) != bk.hitWait)) {
                if (static_cast<int32_t>(g.seq - p.due) < 600) later.push_back(p);   // (bouncing: when it is over)
                break;
            } else if (EnemyState(actor) == bk.hitWait) {
                // (In that state already, by its runner's word, and never made to look it: the blocks not known here.)
                LookUsed(actor);
            } else {
                GuestCall change;
                change.c->gpr[3] = actor + kActStateMgr;
                change.c->gpr[4] = bk.hitWait;
                g.applyingRemote = true;
                change.Run(Memory::Read32(Memory::Read32(actor + kActStateMgr) + 24));
                g.applyingRemote = false;
                g.remoteDrivenAt[Memory::Read32(actor)] = g.seq;
                LookUsed(actor);
            }
            if (g.usedLogs++ < 60) {
                OLOG("online: block at %.0f,%.0f (profile %u) used in another game: here too%s\n", RdF(actor + bk.home),
                     RdF(actor + bk.home + 4), Profile(actor), kind == kObjBlockHidden && IsObjBlock(actor) ? " (it was hidden)" : "");
            }
            break;
        }
    }
    g.pendingUsed.insert(g.pendingUsed.end(), later.begin(), later.end());
}

// All the while: every block of this area that is known to be used or broken is so here, in what it is and in how it
// is drawn, whatever became of the news of it (come while it was being made, put over by something else, ...).
void SeeToBlocks() {
    if (g.coop || g.offline || g.courseFrames < 100) return;
    if (g.courseFrames % 15 == 0 && g.pswBits == 0) {   // (a P switch on: bricks are coins for now)
        const uint32_t bg = Memory::Read32(kBgInstance);
        for (const auto& [place, e] : g.tiles) {
            if (!InRam(bg)) break;
            if ((e.a >> 24) != g.area || ((e.a >> 16) & 0xFF) != 0) continue;
            auto at = g.tileAt.find(place);
            if (at != g.tileAt.end() && g.seq - at->second < 200) continue;
            const uint32_t x = e.b >> 16, y = e.b & 0xFFFF, tile = TileKey(x, y);
            if (Bouncing(g.ownBounces, tile) || Bouncing(g.playedBounces, tile) || g.heldTiles.count(tile) != 0) continue;
            const uint32_t kind = e.c & 0xFFFF;
            const uint32_t want = (kind & 0x8000u) != 0 ? kind & 0x7FFFu : kind < 512 ? Memory::Read16(0x802EF9B8u + 2 * kind) : 0xFFFFu;
            if (want == 0xFFFFu) continue;   // (no tile of its own: a mark on the one there)
            GuestCall unit;
            unit.c->gpr[3] = bg;
            unit.c->gpr[4] = x;
            unit.c->gpr[5] = y;
            unit.c->gpr[6] = 0;
            unit.c->gpr[7] = unit.Scratch(0);
            unit.c->gpr[8] = 1;
            Memory::Write32(unit.Scratch(0), 0);
            const uint32_t cell = unit.Run(0x80077520u);
            if (Memory::Read32(unit.Scratch(0)) == 0 || !InMem(cell)) continue;
            const uint32_t is = Memory::Read16(cell);
            uint32_t drawn = want;
            if (const uint32_t map = Memory::Read32(bg + 589824u + 2624u); InMem(map)) {   // (what is drawn: a map of its own)
                const uint32_t cx = (x >> 4) - Memory::Read16(map + 36), cy = (y >> 4) - Memory::Read16(map + 38), wide = Memory::Read16(map + 48);
                if (cx < wide && cy < Memory::Read16(map + 50) && InMem(Memory::Read32(map + 40))) {
                    drawn = Memory::Read16(Memory::Read32(map + 40) + 2 * (wide * cy + cx));
                }
            }
            if (((is ^ want) & 0x3FFu) == 0 && ((drawn ^ want) & 0x3FFu) == 0) continue;
            if (g.blockLogs++ < 100) {
                OLOG("online: block at %u,%u was %03X, drawn %03X, and is %03X (%u): put right\n", x, y, is & 0x3FFu, drawn & 0x3FFu, want & 0x3FFu, kind);
            }
            ApplyTile(e);
            g.tileAt[place] = g.seq;   // (not again at once)
        }
    }
    if (g.courseFrames % 30 != 7 || g.usedBlocks.empty()) return;
    std::vector<uint32_t> broken;
    for (const auto& [flag, actor] : g.flagToActor) {
        const BlockKind* bk = BlockKindOf(actor);
        if (bk == nullptr || Memory::Read32(actor + kActSpawnFlag) != flag) continue;
        const uint64_t key = BlockKey(g.area, RdF(actor + bk->home), RdF(actor + bk->home + 4));
        auto used = g.usedBlocks.find(key);
        auto at = g.usedAt.find(key);
        if (used == g.usedBlocks.end() || at == g.usedAt.end() || g.seq - at->second < 150) continue;
        const uint32_t kind = Memory::Read32(actor + bk->kind);
        const bool hidden = kind == kObjBlockHidden && IsObjBlock(actor);
        // (One left in HitWait looking new: seen to as well. So the blocks not known here were, after a state followed.)
        const uint32_t state = EnemyState(actor);
        if (kind == kObjBlockUsed || (!hidden && state != bk->wait && !(used->second == 1 && state == bk->hitWait))) continue;
        if (used->second == 1) {
            bool waits = false;
            for (const Game::PendingUsed& p : g.pendingUsed) waits = waits || p.key == key;
            if (!waits) g.pendingUsed.push_back({key, g.seq});
        } else if (used->second == UsedAnswer(3) && kind == 2) {   // a brick, broken there
            broken.push_back(actor);
        }
    }
    for (const uint32_t actor : broken) {   // (as its own break ends it, 0x80A76A10)
        if (g.blockLogs++ < 100) {
            const BlockKind& bk = *BlockKindOf(actor);
            OLOG("online: brick at %.0f,%.0f broken in another game: gone here too\n", RdF(actor + bk.home), RdF(actor + bk.home + 4));
        }
        g.applyingRemote = true;
        GuestCall off;
        off.c->gpr[3] = actor + 1332;
        off.Run(0x8007F950u);
        GuestCall gone;
        gone.c->gpr[3] = actor;
        gone.c->gpr[4] = 1;
        gone.Run(0x80064D10u);
        g.applyingRemote = false;
    }
}

// dObjBlockMng_c::set_objblock_check(place, area, how, kind): used here. And the look-up of one being made.
extern "C" void func_800D0470(CpuContext* ctx);
extern "C" void Online_SetObjBlockCheck(CpuContext* ctx) {
    if (g.active && g.inCourse && !g.coop && !g.offline && !g.applyingRemote && !g.revealing && InMem(ctx->gpr[4])) {
        const float x = RdF(ctx->gpr[4]), y = RdF(ctx->gpr[4] + 4);
        const uint32_t area = ctx->gpr[5] & 0xFF, how = ctx->gpr[6] & 0xFF;
        const uint64_t key = BlockKey(static_cast<uint8_t>(area), x, y);
        g.usedBlocks[key] = UsedAnswer(how);
        g.usedAt[key] = g.seq;
        Event e;
        e.type = kEvBlockUsed;
        e.course = g.course;
        e.a = (area << 24) | (how << 16);
        e.b = static_cast<uint32_t>(key);
        e.c = Memory::Read32(ctx->gpr[4]);
        e.d = Memory::Read32(ctx->gpr[4] + 4);
        OnlineClient::SendEvent(e);
        if (area == g.area) {   // ours to run from now: its bounce and what comes out of it are this game's (OwnEnemy)
            for (const auto& [flag, actor] : g.flagToActor) {
                const BlockKind* bk = BlockKindOf(actor);
                if (bk != nullptr && Memory::Read32(actor + kActSpawnFlag) == flag &&
                    BlockKey(g.area, RdF(actor + bk->home), RdF(actor + bk->home + 4)) == key) {
                    if (g_blockHitByUs.size() > 256) g_blockHitByUs.clear();
                    g_blockHitByUs[actor] = g.seq;
                }
            }
        }
        if (g.usedLogs++ < 60) OLOG("online: block at %.0f,%.0f used here (%u)\n", x, y, how);
    }
    func_800D0470(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x800D0470, Online_SetObjBlockCheck, "Online_SetObjBlockCheck_800d0470");
extern "C" void func_800D0520(CpuContext* ctx);
extern "C" void Online_ObjBlockCheck(CpuContext* ctx) {
    if (g.active && !g.coop && !g.offline && !g.usedBlocks.empty() && g.inCourse && InMem(ctx->gpr[4])) {
        auto it = g.usedBlocks.find(BlockKey(static_cast<uint8_t>(ctx->gpr[5]), RdF(ctx->gpr[4]), RdF(ctx->gpr[4] + 4)));
        if (it != g.usedBlocks.end()) {
            ctx->gpr[3] = it->second;
            return;
        }
    }
    func_800D0520(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x800D0520, Online_ObjBlockCheck, "Online_ObjBlockCheck_800d0520");

// Who simulates a course sprite: the nearest player in its area (the one it is about to deal with),
// kept while it is about as near as the nearest, so it does not flip back and forth.
// How far each player is from x,y (1e30: not here).
void PlayerDistances(float x, float y, const OnlineClient::View& view, float d[kMaxPlayers]) {
    for (int i = 0; i < kMaxPlayers; ++i) {
        d[i] = 1e30f;
        if (i == view.localSlot) {
            if (InRam(g.localPlayer)) d[i] = std::hypot(RdF(g.localPlayer + kActPos) - x, RdF(g.localPlayer + kActPos + 4) - y);
        } else {
            const OnlineClient::PeerView& p = view.peers[i];
            if (!p.connected || p.samples == 0) continue;
            const PlayerState& s = p.recent[0].state;
            if (s.course != g.course || s.area != g.area || (s.flags & kPsVisible) == 0) continue;
            if (OnlineClient::NowMs() - p.recent[0].arrivedMs > 1000.0) continue;
            d[i] = std::hypot(s.pos[0] - x, s.pos[1] - y);
        }
    }
}

int EntityOwner(uint64_t key, float x, float y, const OnlineClient::View& view) {
    float d[kMaxPlayers];
    PlayerDistances(x, y, view, d);
    int best = -1;
    for (int i = 0; i < kMaxPlayers; ++i) {
        if (d[i] < 1e29f && (best < 0 || d[i] < d[best])) best = i;
    }
    auto it = g.entityOwner.find(key);
    if (it != g.entityOwner.end() && it->second >= 0 && it->second < kMaxPlayers && best >= 0 &&
        d[it->second] <= d[best] + 48.0f) {
        best = it->second;
    }
    g.entityOwner[key] = best;
    return best;
}

// Who runs a course enemy, as one decision every game comes to: the highest ownership generation, then
// the lowest slot (see EntityState::gen). This game takes an enemy over (gen + 1) when its player has
// just hit it (stomped, kicked, ... its state changed here: otherwise the runner would undo that), or is
// much nearer to it than its runner (or the runner is gone). Never by each game's own guess alone: two
// games running the same enemy each ignore the other, and it drifts apart.
uint32_t EnemyState(uint32_t actor);
bool StateShared(uint32_t id);
bool IsDieState(uint32_t id);
bool IceState(uint32_t id);
void ApplyStep(const Event& e);
bool HeldByUs(uint32_t actor);
bool IsBoss(uint32_t actor);
bool BossSettled(uint32_t actor);
bool EachGamesOwn(uint32_t actor);
bool IsScrew(uint32_t actor);
constexpr float kTakeoverMargin = 160.0f;   // this much nearer than its runner (was 96)...
constexpr uint32_t kTakeoverHold = 45;      // ...for this many frames on end...
constexpr uint32_t kTakeoverCooldown = 120; // ...and not within this many frames of its last change of hands
bool IsPlatform(uint32_t actor);
bool GoesWhenRidden(uint32_t actor);
bool RiddenLiftGoes(uint32_t state);
// ---- an enemy on a Yoshi's tongue or in its mouth ----
// The rider's game eats (Online_YoshiHitTongue) and runs what it has eaten for as long as it has it. The other games'
// copies were left walking: a Koopa walked on the spot in the Yoshi's mouth for as long as it was held. Now a copy goes
// onto the tongue of that Yoshi's copy and into its mouth by the game's own way (dEn_c::setEatTongue, StateID_EatIn ->
// EatNow), and comes out when its runner's does (spat: a shell sliding; let go: as it was).
constexpr uint32_t kEnEatIn = 0x80358084u, kEnEatNow = 0x803580C4u;   // dEn_c::StateID_EatIn, _EatNow
bool EnEatState(uint32_t st) { return st == kEnEatIn || st == kEnEatNow; }
bool RiddenElsewhere(uint64_t key);
// Where an enemy's class has setEatTongue in its vtable (0: not an enemy that is eaten this way).
uint32_t EatSlot(uint32_t actor) {
    static std::unordered_map<uint32_t, uint32_t> known;
    const uint32_t vt = Memory::Read32(actor + 0x60);
    auto it = known.find(vt);
    if (it != known.end()) return it->second;
    uint32_t slot = 0;
    for (uint32_t i = 8; InRam(vt) && i < 480; i += 4) {
        const uint32_t f = Memory::Read32(vt + i);
        if ((f == 0x80097C40u || f == 0x8003A570u) && Memory::Read32(vt + i + 4) == 0x80097CB0u) { slot = i; break; }
    }
    return known[vt] = slot;
}
// The copy here of the Yoshi that player rides.
uint32_t YoshiCopyOf(int slot) {
    for (const auto& [key, y] : g.yoshis) {
        auto who = g.yoshiRemoteSlot.find(key);
        if (InRam(y) && who != g.yoshiRemoteSlot.end() && who->second == slot && RiddenElsewhere(key)) return y;
    }
    return 0;
}
void FollowEaten(uint32_t actor, uint64_t key, int slot, uint32_t theirs) {
    const uint32_t mine = EnemyState(actor);
    const uint32_t at = EatSlot(actor);
    if (at == 0 || theirs == 0 || mine == 0) return;
    const uint32_t vt = Memory::Read32(actor + 0x60);
    if (EnEatState(theirs)) {
        if (!EnEatState(mine)) {
            const uint32_t yoshi = YoshiCopyOf(slot);
            if (yoshi == 0) return;
            Memory::Write32(actor + kActEatenBy, Memory::Read32(yoshi));
            Memory::Write8(actor + kActEatStage, 1);
            GuestCall eat;
            eat.c->gpr[3] = actor;
            eat.c->gpr[4] = yoshi;
            g.applyingRemote = true;
            eat.Run(Memory::Read32(vt + at));
            g.applyingRemote = false;
            g.remoteDrivenAt[Memory::Read32(actor)] = g.seq;
            if (g.stateLogs++ < 300) {
                OLOG("online: enemy %012llX (profile %u) on the tongue of player %d's Yoshi, as there\n",
                     static_cast<unsigned long long>(key), Profile(actor), slot + 1);
            }
        }
        else if (const uint32_t yoshi = YoshiCopyOf(slot); yoshi != 0 && Memory::Read32(actor + kActEatenBy) != Memory::Read32(yoshi)) {
            Memory::Write32(actor + kActEatenBy, Memory::Read32(yoshi));   // (was on another Yoshi's tongue here: theirs has it)
            if (Memory::Read8(actor + kActEatStage) == 0) Memory::Write8(actor + kActEatStage, 1);
        }
        if (theirs == kEnEatNow && Memory::Read8(actor + kActEatStage) == 1) Memory::Write8(actor + kActEatStage, 2);   // (EatIn goes on to EatNow by it)
    } else if (EnEatState(mine) && !IsDieState(theirs)) {
        // Out again: its size and its touch back (setEatTongueOff, which puts it in the state it was in; what it is in
        // there now follows as any state does).
        Memory::Write32(actor + kActEatenBy, 0);
        Memory::Write8(actor + kActEatStage, 0);
        for (int i = 0; i < 3; ++i) Memory::Write32(actor + 220 + 4 * i, Memory::Read32(actor + 880 + 4 * i));
        GuestCall off;
        off.c->gpr[3] = actor;
        off.c->gpr[4] = 0;
        g.applyingRemote = true;
        off.Run(Memory::Read32(vt + at + 4));
        g.applyingRemote = false;
        g.remoteDrivenAt[Memory::Read32(actor)] = g.seq;
        g.lastAppliedState[key] = 0;   // (so that their state is put on it now)
        if (g.stateLogs++ < 300) {
            OLOG("online: enemy %012llX (profile %u) out of player %d's Yoshi's mouth, as there (%s)\n",
                 static_cast<unsigned long long>(key), Profile(actor), slot + 1, StateName(theirs).c_str());
        }
    }
}
bool OwnEnemy(uint64_t key, uint32_t actor, const OnlineClient::View& view) {
    const int me = view.localSlot;
    auto it = g.entityOwner.find(key);
    if (it == g.entityOwner.end() || it->second < 0) {   // nobody has said yet: the nearest, as everyone sees it
        return EntityOwner(key, RdF(actor + kActPos), RdF(actor + kActPos + 4), view) == me;
    }
    if (it->second == me) return true;
    const char* why = nullptr;
    // A block our player has just hit, run by another player: ours now. Left with its runner, the runner's copy (made
    // used there at once, on our word) was told back to us, and our bounce was cut off before the item came out.
    // (Once: both hitting it at once, each took it back from the other for a second.)
    if (auto hit = g_blockHitByUs.find(actor); hit != g_blockHitByUs.end()) {
        if (g.seq - hit->second < 60) why = "our player hit the block";
        g_blockHitByUs.erase(hit);
    }
    // On our Yoshi's tongue or in its mouth: ours for as long as it is. Its runner's Yoshi has it too (both tongues
    // caught it before either game heard of the other): one has it, the lower slot's. (Each took it back from the
    // other ten times a second for as long as both held it.) Ours lets go: empty mouth, and the copy goes to theirs.
    if (const uint32_t ours = InRam(g.localPlayer) ? RideYoshi(g.localPlayer) : 0;
        why == nullptr && InRam(ours) && Memory::Read8(actor + kActEatStage) != 0 && Memory::Read32(actor + kActEatenBy) == Memory::Read32(ours)) {
        auto theirs = g.lastRemoteState.find(key);
        if (theirs != g.lastRemoteState.end() && EnEatState(theirs->second) && it->second < me) {
            if (Memory::Read32(ours + kYoshiEating) == Memory::Read32(actor)) Memory::Write32(ours + kYoshiEating, 0);
            Memory::Write32(actor + kActEatenBy, 0);   // (FollowEaten ties it to their Yoshi's copy)
            if (Memory::Read32(ours + kYoshiEatStateNow) != kYoshiStateEatNone) {
                GuestCall none;
                none.c->gpr[3] = ours;
                none.c->gpr[4] = kYoshiStateEatNone;
                none.Run(kFnYoshiChangeEatState);
            }
            if (const uint32_t mdl = Memory::Read32(ours + kYoshiMdl); InRam(mdl)) {
                Memory::Write32(mdl + kYoshiMdlFlags, Memory::Read32(mdl + kYoshiMdlFlags) & ~kYoshiMouthFull);
                Memory::Write32(mdl + kYoshiMdlMouth, 0);
            }
            OLOG("online: enemy %012llX (profile %u) caught by player %d's Yoshi and ours at once: theirs, ours lets go\n",
                 static_cast<unsigned long long>(key), Profile(actor), it->second + 1);
        } else {
            why = "caught by our Yoshi";
        }
    }
    auto touch = g.localTouch.find(actor);
    if (touch != g.localTouch.end() && g.seq - touch->second < 20) {
        const uint32_t st = EnemyState(actor);
        auto remote = g.lastRemoteState.find(key);
        // (Changed by the touch: only walking or attacking where its runner's copy turns is no hit. A
        // Broozer punching our player went from game to game all the time, each time another target.)
        auto from = g.touchFrom.find(actor);
        if (st != 0 && (StateShared(st) || IsBoss(actor)) && remote != g.lastRemoteState.end() && remote->second != 0 &&
            st != remote->second && BossSettled(actor) &&
            (from == g.touchFrom.end() || from->second.state != st)) {
            why = "hit by our player";
        }
    }
    // Picked up by our player (it, or its ice block): ours to carry and throw, the others follow.
    if (why == nullptr && HeldByUs(actor)) {
        if (g.ourHeld != actor || g.ourHeldLast + 2 < g.seq) { g.ourHeld = actor; g.ourHeldSince = g.seq; }
        g.ourHeldLast = g.seq;
        // In its runner's hands as well: both picked it up before hearing of each other, or it was taken out of
        // the stand-in's hands here. One has it: who held it well before, else the lower slot. (Each game taking
        // it back from the other went on for as long as both held it.)
        const int owner = it->second;
        if (owner < kMaxPlayers) {
            const Game::HeldThing& h = g.heldBy[owner];
            if (h.actor == actor && g.seq - h.seenAt <= 10 && (h.since + 60 < g.ourHeldSince || owner < me)) {
                if (g.heldLogs++ < 60) {
                    OLOG("online: enemy %012llX (profile %u) is in player %d's hands too: theirs, we let go\n",
                         static_cast<unsigned long long>(key), Profile(actor), owner + 1);
                }
                GuestCall call;
                call.c->gpr[3] = g.localPlayer;
                call.Run(kFnReleaseCarryActor);
                g.ourHeld = 0;
                return false;
            }
        }
        why = "our player holds it";
    }
    // A door our player goes through: shown from here (not passed to and fro while two are in it).
    if (why == nullptr && IsDoor(actor) && DoorInOurUse(actor)) {
        auto changed = g.genChangedAt.find(key);
        if (changed == g.genChangedAt.end() || g.seq - changed->second >= kTakeoverCooldown) why = "our player uses this door";
    }
    // A lift that goes while stood on (GoesWhenRidden): ours when it goes here (only our own player sets our copy off)
    // and not in its runner's game. Otherwise its runner keeps it: never by its age, nor by who is nearer.
    if (why == nullptr && GoesWhenRidden(actor)) {
        g.platformOlder.erase(key);
        auto told = g_riddenRunner.find(key);
        auto changed = g.genChangedAt.find(key);
        const bool settled = changed == g.genChangedAt.end() || g.seq - changed->second >= 30;
        if (RiddenLiftGoes(EnemyState(actor)) && told != g_riddenRunner.end() && told->second != 0 && !RiddenLiftGoes(told->second) &&
            settled) {
            why = "our player stands on it (it goes here, not in its runner's game)";
        } else {
            float d[kMaxPlayers];
            PlayerDistances(RdF(actor + kActPos), RdF(actor + kActPos + 4), view, d);
            const int owner = it->second;
            if (owner >= 0 && owner < kMaxPlayers && d[owner] < 1e29f) return false;
        }
    }
    // A platform our player stands on and its runner's player does not: ours, so it is never put right under our
    // feet, and the others see it a moment late together with us.
    if (why == nullptr && g.ourStep == key && it->second < kMaxPlayers &&
        !(g.stepped[it->second].on && g.stepped[it->second].key == key)) {
        auto changed = g.genChangedAt.find(key);
        if (changed == g.genChangedAt.end() || g.seq - changed->second >= 30) why = "our player stands on it";
    }
    if (IsScrew(actor)) {   // whose player turns it runs it, and keeps it
        auto w = g.screws.find(actor);
        auto changed = g.genChangedAt.find(key);
        const int owner = it->second;
        // (Both spinning on it: it stays whose it is. Passed to and fro it shook.)
        const bool theirs = w != g.screws.end() && owner >= 0 && owner < kMaxPlayers && w->second.othersAt[owner] != 0 &&
                            g.seq - w->second.othersAt[owner] < 30;
        if (w != g.screws.end() && !theirs && w->second.turnedAt != 0 && g.seq - w->second.turnedAt < 5 &&
            (changed == g.genChangedAt.end() || g.seq - changed->second >= 60)) {
            why = "our player turns it";
        } else {
            float d[kMaxPlayers];
            PlayerDistances(RdF(actor + kActPos), RdF(actor + kActPos + 4), view, d);
            if (owner >= 0 && owner < kMaxPlayers && d[owner] < 1e29f) return false;
        }
    }
    // Its runner says nothing of it: each game took another for the nearest as it was made, and none ran it (sparks, the
    // meteors and item bubbles of Bowser's Keep, for minutes). (What is out of everyone's sight is told of once a second.)
    if (why == nullptr && !IsPlatform(actor) && !IsBlock(actor) && !EachGamesOwn(actor) && Profile(actor) != 401 && Profile(actor) != 407) {   // (401, 407: coins)
        auto told = g.lastReportSeq.find(key);
        if (told != g.lastReportSeq.end() && g.seq - told->second < 150) g.runnerQuiet.erase(key);
        else if (g.seq - g.runnerQuiet.emplace(key, g.seq).first->second > 90) {
            g.runnerQuiet.erase(key);
            why = "nobody ran it";
        }
    }
    if (why == nullptr && g.platformOlder.erase(key) != 0) why = "our copy of the platform is further on";
    if (why == nullptr) {
        float d[kMaxPlayers];
        PlayerDistances(RdF(actor + kActPos), RdF(actor + kActPos + 4), view, d);
        const int owner = it->second;
        // Frozen, or flying (thrown, kicked): its runner keeps it, wherever it goes.
        // (Or eaten by its runner's Yoshi.)
        const bool keep = IceState(EnemyState(actor)) || std::fabs(RdF(actor + kActSpeed)) > 1.5f || IsBoss(actor) || EnEatState(EnemyState(actor));
        // By distance only when it lasts, and not soon after it last changed hands: each game judges
        // "nearer" from its own slightly late view of where everyone is, and two players close together
        // would otherwise pass it back and forth every second or two (each pass a hitch).
        // (Nor a platform its runner's player stands on.)
        const bool stood = owner < kMaxPlayers && g.stepped[owner].on && g.stepped[owner].key == key;
        const bool nearer = !keep && !stood && d[me] + kTakeoverMargin < d[owner];
        if (!nearer) g.nearerSince.erase(key);
        if (owner >= kMaxPlayers || d[owner] >= 1e29f) {
            why = "its runner is gone";
        } else if (nearer) {
            auto since = g.nearerSince.emplace(key, g.seq).first;
            auto changed = g.genChangedAt.find(key);
            const bool settled = changed == g.genChangedAt.end() || g.seq - changed->second >= kTakeoverCooldown;
            if (g.seq - since->second >= kTakeoverHold && settled) why = "we are much nearer";
        }
    }
    if (why == nullptr) return false;
    // A lift that goes while stood on, ours from now (its runner left, or died on it): our copy was only put where
    // theirs was, and waits there for good, half way up. Not stood on here, it goes home from where it is.
    if (GoesWhenRidden(actor) && !RiddenLiftGoes(EnemyState(actor))) {
        constexpr uint32_t kRiddenLiftReturns = 0x8035408Cu;   // daLiftDownOnBase_c::StateID_Return
        auto told = g_riddenRunner.find(key);
        if (told != g_riddenRunner.end() && (RiddenLiftGoes(told->second) || told->second == kRiddenLiftReturns) &&
            EnemyState(actor) != kRiddenLiftReturns) {
            PushState(actor, kRiddenLiftReturns);
        }
    }
    const uint16_t gen = ++g.entityGen[key];
    if (g.ownerLogs++ < 200) {
        OLOG("online: enemy %012llX (profile %u) ours now (gen %u, from player %d): %s\n",
             static_cast<unsigned long long>(key), Profile(actor), gen, it->second + 1, why);
    }
    it->second = me;
    g.touchFrom.erase(actor);
    g.localTouch.erase(actor);
    g.stateMismatch[key] = 0;
    g.genChangedAt[key] = g.seq;
    g.nearerSince.erase(key);
    g.platSent.erase(key);   // (told at once)
    g.entSent.erase(key);
    return true;
}

// Enemies that died here (however: stomped, fire, a shell, ...; many fall off the screen and are then
// only scrolled out, never "deleted"): gone for good, for everyone. Enemies this game runs itself, and
// (followed copies too: an enemy another player runs, stomped or shot here, is defeated all the same;
// dEn_c only sets this when something hits it).
void CheckDeaths(const OnlineClient::View& view) {
    (void)view;
    std::vector<std::pair<uint64_t, uint32_t>> dead;
    for (const auto& [flag, actor] : g.flagToActor) {
        if (!InRam(actor) || Memory::Read32(actor + kActSpawnFlag) != flag) continue;
        if (Memory::Read8(actor + kActKind) != kKindEnemy) continue;
        // (The game's mark counts with its death state only. Newer's Shy Guy has a 1 there all its life and no death
        // state: taken for marked, it was passed over here, and one beaten in one game walked on in the others. 7-3.)
        const bool marked = Memory::Read8(actor + kEnDead) != 0 && InRam(Memory::Read32(actor + kEnDeathState));
        if (!marked && (IsBoss(actor) || !IsDieState(EnemyState(actor)))) continue;
        if (Profile(actor) == kProfileGoalPole || EachGamesOwn(actor)) continue;
        const uint64_t key = g.flagToKey[flag];
        if (g.seenDead.insert(key).second) {
            ODBG("online: enemy %012llX died here, profile %u (t=%lld)\n", static_cast<unsigned long long>(key),
                 Profile(actor), WallMs());
        }
        if (g.killed.count(key) != 0) continue;
        dead.push_back({key, actor});
    }
    if (g.noDeathCheck) return;
    for (const auto& [key, actor] : dead) {
        ++g.sentDeaths;
        if (g.heldSent.count(key) != 0) {   // (one our player carried: thrown, broken)
            OLOG("online: enemy %012llX (profile %u), carried by our player before, died here: the others hear of it\n",
                 static_cast<unsigned long long>(key), Profile(actor));
        }
        ReportKill(key, "died", actor);
    }
}

// Enemies (and spawned items) are simulated by one player each and followed by the others.
// ---- Yoshis ----
bool IsYoshiKey(uint64_t key) { return (key >> 56) == 0xFD; }

// The Yoshi this player rides: the one right under it (dAcPy_c::getRideYoshi goes by a status bit
// that is not set where this runs).
uint32_t RideYoshi(uint32_t player) {
    if (!InRam(player)) return 0;
    // Riding a Yoshi: status bit 75 (daPlBase_c +0x1014 bits, as dAcPy_c::getRideYoshi tests); the one
    // ridden is the actor whose id (fBase_c +0) the player keeps at +4104 (the nearest Yoshi is not it
    // when two players ride side by side).
    if ((Memory::Read32(player + 0x1014 + 8) & (1u << 11)) == 0) return 0;
    const uint32_t id = Memory::Read32(player + 4104);
    for (const auto& [key, yoshi] : g.yoshis) {
        if (InRam(yoshi) && Memory::Read32(yoshi) == id) return yoshi;
    }
    // Not made through Online_Construct while the course was ours (the Yoshi a rider brings through
    // a pipe is made as the area starts): found by its id (fManager_c::searchBaseByID) and taken in.
    if (g.active && g.inCourse && !g.tearingDown && g.localSlot >= 0 && player == g.localPlayer) {
        GuestCall find;
        find.c->gpr[3] = id;
        const uint32_t yoshi = find.Run(kFnSearchBaseById);
        if (InRam(yoshi) && Profile(yoshi) == kProfileYoshi && g.yoshiKeys.count(yoshi) == 0) {
            const uint64_t key = kYoshiKeyTag | (static_cast<uint64_t>(g.localSlot & 0xFF) << 32) |
                                 (0x800000u | (++g.yoshiCounter & 0x7FFFFF));
            RegisterYoshi(key, yoshi, Memory::Read32(yoshi + 4));
            OLOG("online: Yoshi %012llX here (the one we ride, id %08X, settings %08X)\n",
                 static_cast<unsigned long long>(key), id, Memory::Read32(yoshi + 4));
            return yoshi;
        }
    }
    if (g.rideMissLogs < 5) {
        ++g.rideMissLogs;
        OLOG("online: riding Yoshi id %08X, not one we know\n", id);
    }
    return 0;
}

void RegisterYoshi(uint64_t key, uint32_t actor, uint32_t settings) {
    g.yoshis[key] = actor;
    g.yoshiKeys[actor] = key;
    g.yoshiSettings[key] = settings;
    g.hatched.insert(key);
}

// On this player's screen, or within `margin` of it.
bool NearScreen(float x, float y, float margin) {
    const uint32_t param = Memory::Read32(kBgParameter);
    if (!InRam(param)) return false;
    const float left = RdF(param + 0x38), top = RdF(param + 0x3C), width = RdF(param + 0x40), height = RdF(param + 0x44);
    return x > left - margin && x < left + width + margin && y < top + margin && y > top - height - margin;
}

// Another game's Yoshi: this game's copy goes where it is (made here if this game has none, near this
// player's screen: out of a block there, or this player back in the course). Not the one this player rides.
constexpr uint32_t kStateAfterRide = 0x80375C6Cu;
void FollowYoshi(const OnlineClient::RemoteEntity& r) {
    if (g.tearingDown) return;   // the course is going away: nothing made in it any more (it would never go)
    const uint64_t key = r.state.key;
    if (g.killed.count(key) != 0 || !InRam(g.localPlayer)) return;
    if (r.state.state != 0) g.yoshiThere[key] = r.state.state;   // (its egg here hatches the same: Online_Construct)
    auto it = g.yoshis.find(key);
    const uint32_t actor = it != g.yoshis.end() ? it->second : 0;
    if (!InRam(actor)) {
        if (!NearScreen(r.state.pos[0], r.state.pos[1], 48.0f)) return;   // the game would cull it at once
        // Its egg is still whole here (it was told of late): that hatches it in a moment. Made now as well, the egg
        // would hatch a second one. (Not for ever, should the egg be stuck: then the egg goes.)
        const uint64_t egg = kItemKeyTag | (key & 0x00FFFFFFFFFFFFFFull);
        if (auto e = g.netItems.find(egg); e != g.netItems.end() && e->second.profile == kProfileYoshiEgg && InRam(e->second.actor)) {
            const uint32_t since = g.yoshiEggWait.emplace(key, g.seq).first->second;
            if (g.seq - since < 180) return;
            OLOG("online: player %d's Yoshi %012llX is out, its egg here is not: the egg goes\n", r.slot + 1,
                 static_cast<unsigned long long>(key));
            const uint32_t shell = e->second.actor;
            g.killed.insert(egg);
            ForgetItem(shell);
            GuestCall del;
            del.c->gpr[3] = shell;
            del.c->gpr[4] = 1;
            g.applyingRemote = true;
            del.Run(kFnDeleteActor);
            g.applyingRemote = false;
        }
        GuestCall call;
        const uint32_t pos = call.Scratch(0), ang = call.Scratch(16);
        Memory::WriteFloat32(pos, r.state.pos[0]);
        Memory::WriteFloat32(pos + 4, r.state.pos[1]);
        Memory::WriteFloat32(pos + 8, RdF(g.localPlayer + kActPos + 8));
        Memory::Write16(ang, 0); Memory::Write16(ang + 2, 0); Memory::Write16(ang + 4, 0);
        call.c->gpr[3] = kProfileYoshi;
        call.c->gpr[4] = r.state.state;   // its settings (colour...)
        call.c->gpr[5] = pos;
        call.c->gpr[6] = ang;
        call.c->gpr[7] = 0;
        g.applyingRemote = true;
        const uint32_t made = call.Run(kFnConstruct);
        g.applyingRemote = false;
        if (InRam(made)) {
            RegisterYoshi(key, made, r.state.state);
            OLOG("online: player %d's Yoshi %012llX made here at %.0f,%.0f\n", r.slot + 1,
                 static_cast<unsigned long long>(key), r.state.pos[0], r.state.pos[1]);
        }
        return;
    }
    const bool riddenThere = (r.state.flags & kEntRidden) != 0;
    g.yoshiRemote[key] = r.state;   // its animation, played here too (Online_PlBaseExecute)
    g.yoshiAnimSeq[key] = g.seq;
    if (riddenThere) {
        g.yoshiRemoteSeq[key] = g.seq;
        g.yoshiRemoteSlot[key] = r.slot;
    }
    if (actor == RideYoshi(g.localPlayer)) {
        // Both got on at once (each game let its player on before hearing of the other): the lower
        // slot keeps it, the other gets off.
        if (riddenThere && r.slot < g.localSlot && g.seq - g.rideOffAt[key] > 60 && !PoundedLoose(key)) {
            GuestCall demo;
            demo.c->gpr[3] = g.localPlayer;
            const uint32_t vt = Memory::Read32(g.localPlayer + 0x60);
            const uint32_t change = InMem(vt) ? Memory::Read32(vt + 660) : 0;
            if (demo.Run(0x8004DD00) == 0 && InMem(change)) {   // (in a pipe, a door...: after it)
                g.rideOffAt[key] = g.seq;
                OLOG("online: player %d got on Yoshi %012llX too: theirs, we get off\n", r.slot + 1,
                     static_cast<unsigned long long>(key));
                // As the game itself does with a rider whose Yoshi is gone (dAcPy_c::executeState_RideYoshi): into
                // the state after it, and leaving the riding one lets go of the Yoshi. (Only the Yoshi told, the
                // player sat on in the riding state for good, stuck.)
                GuestCall call;
                call.c->gpr[3] = g.localPlayer;
                call.c->gpr[4] = kStateAfterRide;
                call.c->gpr[5] = 0;
                call.Run(change);
                if (RideYoshi(g.localPlayer) != 0) {
                    OLOG("online: still on it\n");
                }
            }
        }
        return;   // ours to run while we ride it
    }
    // In the colour of the game its egg came from: that one keeps it, unless the others go on in theirs. (Each took
    // up the other's at once, with a long way between them: they swapped, over and over.)
    bool otherColour = r.state.state != 0 && g.yoshiSettings[key] != r.state.state;
    if (!otherColour) {
        g.yoshiOtherColour.erase(key);
    } else if (static_cast<int>((key >> 32) & 0xFF) == g.localSlot) {
        otherColour = g.seq - g.yoshiOtherColour.emplace(key, g.seq).first->second >= 120;
    }
    if (otherColour) {
        g.yoshiOtherColour.erase(key);
        // Hatched here as well as in the game running it, in a colour of its own: made again as there.
        OLOG("online: player %d's Yoshi %012llX is %08X there, %08X here: made again\n", r.slot + 1,
             static_cast<unsigned long long>(key), r.state.state, g.yoshiSettings[key]);
        GuestCall call;
        call.c->gpr[3] = actor;
        call.c->gpr[4] = 1;
        g.applyingRemote = true;
        call.Run(kFnDeleteActor);
        g.applyingRemote = false;
        g.yoshis.erase(key);
        g.yoshiKeys.erase(actor);
        return;
    }
    const float tx = r.state.pos[0], ty = r.state.pos[1];
    float x = RdF(actor + kActPos), y = RdF(actor + kActPos + 4);
    if (std::fabs(tx - x) > 96.0f || std::fabs(ty - y) > 96.0f) { x = tx; y = ty; }
    else { x += (tx - x) * 0.5f; y += (ty - y) * 0.5f; }
    Memory::WriteFloat32(actor + kActPos, x);
    Memory::WriteFloat32(actor + kActPos + 4, y);
    Memory::WriteFloat32(actor + kActSpeed, r.state.speed[0]);
    Memory::WriteFloat32(actor + kActSpeed + 4, r.state.speed[1]);
    Memory::Write8(actor + kActDirection, r.state.direction);
    Memory::Write16(actor + kActAngle + 2, static_cast<uint16_t>(r.state.angleY));
}

// A Yoshi gone here. Gone for good in the game running it (fell, ...): gone everywhere, and not made
// again. Not when the game culls one off the screen, or the course ends.
void YoshiGone(uint32_t actor) {
    auto it = g.yoshiKeys.find(actor);
    if (it == g.yoshiKeys.end()) return;
    const uint64_t key = it->second;
    g.yoshiKeys.erase(it);
    g.yoshis.erase(key);
    if (g.applyingRemote || g.tearingDown || !g.inCourse || g.cullingYoshi > 0) return;
    if (g.seq - g.lastSentFrame[key] > 60) return;   // not ours to run
    if (!g.killed.insert(key).second) return;
    Event e;
    e.type = kEvKill;
    e.course = g.course;
    e.a = (0xFDu << 24) | static_cast<uint32_t>((key >> 32) & 0xFF);
    e.b = static_cast<uint32_t>(key & 0xFFFFFFu);
    OnlineClient::SendEvent(e);
    OLOG("online: Yoshi %012llX gone for good\n", static_cast<unsigned long long>(key));
}

// The state id a state manager's getStateID gives, read as the game's own do: each hands on to the one inside
// it, and the last reads a field. A call into the game for it cost far more, several times an enemy a frame.
// False: one of another kind (the game is asked).
bool ReadStateId(uint32_t obj, uint32_t& id) {
    for (int depth = 0; depth < 4; ++depth) {
        if (!InRam(obj)) return false;
        const uint32_t vt = Memory::Read32(obj);
        if (!InRam(vt)) return false;
        switch (Memory::Read32(vt + 40)) {
        case 0x800128E0u: id = Memory::Read32(obj + 28); return true;   // sStateMethod_c
        case 0x80029590u:                                              // sStateMgr_c<dActorMultiState_c,...>
        case kFnPlainStateMgrGetID: obj += 24; break;                  // sStateMgr_c<dActorState_c,...>
        case kFnStateMgrGetID: obj = Memory::Read32(obj + 124); break; // sStateStateMgr_c
        default: return false;
        }
    }
    return false;
}

// An enemy's state now (0: not one with states).
uint32_t EnemyState(uint32_t actor) {
    uint32_t read = 0;
    const uint32_t mgr = actor + kActStateMgr;
    const uint32_t vt = Memory::Read32(mgr);
    if (!InRam(vt)) return 0;
    if (Memory::Read32(vt + 24) == kFnPlainStateMgrChange) {
        // dActorState_c's one-level manager (platforms...): its state object is inside it (+24).
        const uint32_t innerVt = Memory::Read32(mgr + 24);
        if (!InRam(innerVt)) return 0;
        const uint32_t fn = Memory::Read32(innerVt + 40);
        if (fn < 0x80004000u || fn >= 0x81800000u || (fn & 3u) != 0) return 0;
        if (ReadStateId(mgr + 24, read)) return InRam(read) ? read : 0;
        GuestCall call;
        call.c->gpr[3] = mgr;
        const uint32_t id = call.Run(kFnPlainStateMgrGetID);
        return InRam(id) ? id : 0;
    }
    if (Memory::Read32(vt + 24) != kFnStateMgrChange) return 0;
    // getStateID calls on through the manager's inner one (+124, its vtable +40): an actor being made or
    // deleted can have that unset (a jump to 0, the game stopped: seen in 3-2).
    const uint32_t inner = Memory::Read32(mgr + 124);
    if (!InRam(inner)) return 0;
    const uint32_t innerVt = Memory::Read32(inner);
    if (!InRam(innerVt)) return 0;
    const uint32_t fn = Memory::Read32(innerVt + 40);
    if (fn < 0x80004000u || fn >= 0x81800000u || (fn & 3u) != 0) return 0;
    if (ReadStateId(inner, read)) return InRam(read) ? read : 0;
    GuestCall call;
    call.c->gpr[3] = mgr;
    const uint32_t id = call.Run(kFnStateMgrGetID);
    return InRam(id) ? id : 0;
}

// A state's name ("daEnShell_c::StateID_Slide"...), or "" if it has none.
std::string StateName(uint32_t id) {
    if (!InRam(id)) return "";
    for (uint32_t off : {4u, 8u}) {
        const uint32_t p = Memory::Read32(id + off);
        if (!InRam(p)) continue;
        std::string name;
        for (uint32_t i = 0; i < 80; ++i) {
            const uint8_t ch = Memory::Read8(p + i);
            if (ch == 0) break;
            if (ch < 0x20 || ch > 0x7E) { name.clear(); break; }
            name.push_back(static_cast<char>(ch));
        }
        if (name.size() >= 4) return name;
    }
    return "";
}

// What kind of actor this is for the sync: 0 an ordinary shared one, 1 a boss, 2 a star coin.
// Star coins are each game's own (taken here, the coin was put back into its waiting state from a game
// where it had not been); their collection still goes to the room.
// Bosses are shared, run by one game (the first one in: no handover by distance), with care for their
// intro: see BossSettled.
int SyncKind(uint32_t actor) {
    // The red ring and red coins: each player's own, like star coins (nothing of them goes between games).
    if (const uint16_t pr = Profile(actor); pr == kProfileRedCoin || pr == kProfileRedRing) return 2;
    if (Profile(actor) == kProfileCar) return 2;   // (its player's own: see SeeToCars)
    // Blocks moved in pairs (EN_PAIR_OBJ_PARENT, _CHILD_TORIDE): by the stage's clock, every game the same. Told as well, they
    // were pulled between where the clock and where the other game had them, and stood still or jumped.
    if (const uint16_t pr = Profile(actor); pr == 448 || pr == 451) return 2;
    // A Sledge Bro's hammer (MEGA_HAMMER, daMegaHammer_c) is no boss, though "MegaHammer" is among the names below: as one,
    // no report of it was taken while it waited in his hand ("its intro"), it never left the course (every one thrown
    // fell on below it for good, in every game), and each that did go was told and kept as a boss beaten.
    if (Profile(actor) == 117) return 0;
    const uint32_t state = EnemyState(actor);
    if (state == 0) return 0;
    static std::unordered_map<uint32_t, int> known;
    // Newer's bosses come in through Kamek's magic: a state named ...::StateID_Grow. A class seen in
    // one is a boss (daEnMegaDosun_c, the 2-Tower Thwomp, was missing from the names below: pushed into
    // its runner's fight mid-intro, it crashed the game that came in second).
    static std::unordered_set<std::string> grown;
    auto it = known.find(state);
    int kind;
    if (it != known.end()) {
        kind = it->second;
        if (kind == 0 && !grown.empty()) {
            const std::string name = StateName(state);
            if (grown.count(name.substr(0, name.find("::"))) != 0) known[state] = kind = 1;
        }
    } else {
        const std::string name = StateName(state);
        const std::string cls = name.substr(0, name.find("::"));
        kind = 0;
        for (const char* n : {"Boss", "Kameck", "Kokoopa", "JrClown", "KoopaJr", "FuzzyBear", "MegaGoomba", "CaptainBowser",
                              "MrSun", "Podouble", "Samurshai", "KoopaThrow", "MegaHammer", "MegaDosun",
                              // every other class with a Grow intro in the game's code (nsmbw_linked.rel):
                              "Balboa", "Dreidel", "Ramboo", "IggyWanwan"}) {
            if (name.find(n) != std::string::npos) kind = 1;
        }
        const std::string grow = "::StateID_Grow";
        if (name.size() >= grow.size() && name.compare(name.size() - grow.size(), grow.size(), grow) == 0) {
            grown.insert(cls);
            kind = 1;
        }
        if (grown.count(cls) != 0) kind = 1;
        if (name.find("StarCoin") != std::string::npos) kind = 2;
        if (kind != 0) {
            OLOG("online: %s: %s\n", name.substr(0, name.find("::")).c_str(),
                 kind == 1 ? "a boss (the first game in runs it; the others follow after their intro)" : "each game runs its own");
        }
        known[state] = kind;
    }
    if (kind == 1) {
        g.bossFrame = g.courseFrames;
        g.bossSince.emplace(actor, state);   // its first state here: the intro
    }
    return kind;
}
bool EachGamesOwn(uint32_t actor) { return SyncKind(actor) == 2; }

// Blocks (daEnBlockMain_c's kind: the white bouncy blocks, ? and brick blocks, event blocks): they stay
// where they are; a bounce moves one down or up from its own home and back. Only the bounce goes from
// game to game: never a position (pulled to where another game's copy was in its bounce, a block jumped
// about) nor back into the other game's state while it bounces here.
bool IsThrowable(uint32_t actor);
bool IsBlock(uint32_t actor) {
    if (IsThrowable(actor)) return false;   // (daPowBlock_c...: it goes where it is carried and thrown)
    const uint32_t state = EnemyState(actor);
    if (state == 0) return false;
    static std::unordered_map<uint32_t, bool> known;
    auto it = known.find(state);
    if (it != known.end()) return it->second;
    const std::string name = StateName(state);
    const size_t cls = name.find("::");
    return known[state] = cls != std::string::npos && name.substr(0, cls).find("Block") != std::string::npos;
}
bool IsBoss(uint32_t actor) { return SyncKind(actor) == 1; }
// The players' clown cars (daJrClownForPlayer_c, Bowser's Keep): four stand at the entrance, one for each player
// (their settings' low digit, 1-4). In each game ours is the first, as we are its player 1; the others' are shown
// where they are.
uint32_t CarOf(int index) {
    for (const auto& [flag, actor] : g.flagToActor) {
        if (InRam(actor) && Memory::Read32(actor + kActSpawnFlag) == flag && Profile(actor) == kProfileCar &&
            Memory::Read8(actor + 10) == 1 && (Memory::Read32(actor + 4) & 0xF) == static_cast<uint32_t>(index + 1)) return actor;
    }
    return 0;
}
// The car our player sits in (0: none).
uint32_t OurCarSeat() {
    if (!g.inCourse || g.tearingDown || !InRam(g.localPlayer)) return 0;
    const uint32_t car = CarOf(0);
    return car != 0 && Memory::Read32(car + kCarRider) == g.localPlayer ? car : 0;
}

// Moving platforms (lifts, seesaws, scales, rotating and swinging platforms, rail platforms, wire
// fences...): shared like enemies, by their profile's name (dProf_getName). Not the Dry Bones coaster
// (LINE_TRAIN, daLineTrain_c): each game's own, ridden by its own player. Not the world map's.
std::string ProfileName(uint16_t profile) {
    GuestCall call;
    call.c->gpr[3] = profile;
    const uint32_t p = call.Run(0x801017B0u);
    std::string name;
    if (!InMem(p)) return name;
    for (uint32_t i = 0; i < 48; ++i) {
        const uint8_t ch = Memory::Read8(p + i);
        if (ch < 0x20 || ch > 0x7E) break;
        name.push_back(static_cast<char>(ch));
    }
    return name;
}
bool PlatformProfile(uint16_t profile) {
    static std::unordered_map<uint16_t, bool> known;
    auto it = known.find(profile);
    if (it != known.end()) return it->second;
    const std::string name = ProfileName(profile);
    bool yes = false, clock = false;
    for (const char* n : {"LIFT", "SEESAW", "BALANCE", "SCALES", "RAIL_POLY", "ASHIBA", "HURIKO", "BURANKO",
                          "WATERWHEEL", "OBJ_SPIN", "SPIN_WIRE", "WIRE_MOVE", "WIRE_TURN", "ELASTIC_KINOKO",
                          "MOVE_ON_GHOST", "ROT_DOKAN", "ROT_BARNAR"}) {
        if (name.find(n) != std::string::npos) yes = true;
    }
    // The great spiked pillars (EN_BIGPILE_*, EN_SUPER_BIGPILE_*, EN_GOKUBUTO_BIGPILE_*): out and back by the clock.
    // Followed like enemies, another game's copy came behind by the ping and was put into each next move, over and over.
    // Not Morton's: part of his fight. The nuts on their bolts: turned by who runs on them (IsNut).
    if (name.find("BIGPILE") != std::string::npos && name.find("MORTON") == std::string::npos) yes = true;
    if (name == "NUT") yes = true;
    if (name.rfind("OBJ_CENTER", 0) == 0 || name == "EN_HATENA_BLOCK_LINE" || name == "EN_RENGA_BLOCK_LINE") yes = true;
    if (name == "EN_LIFT_HAMMERBROS") yes = false;   // (the Hammer Bro who rides one: an enemy, who jumps and throws as he likes)
    // Found shared by nobody by the test of every sprite: geysers and lava spouts, the ghost houses' turning rooms, turning
    // cannons, water that rises (all by the clock: OnlyByClock); rail mushrooms, the boat, tipping floors, wrenches; the
    // volcano (KazanTell).
    for (const char* n : {"INTERMITTENT", "ROTATION_GHOST_PARENT", "ROT_CANNON", "ROT_DOKAN_CANNON", "WATER_MOVE", "LINE_KINOKO_BLOCK",
                          "NICE_BOAT", "GURA_YUKA", "SPANA", "KAZAN_MGR"}) {
        if (name.find(n) != std::string::npos) yes = clock = true;
    }
    if (name.rfind("WM_", 0) == 0 || name.find("LINE_TRAIN") != std::string::npos || (!clock && name.find("CANNON") != std::string::npos)) {
        yes = false;
    }
    if (yes) OLOG("online: profile %u (%s): a moving platform, shared\n", profile, name.c_str());
    return known[profile] = yes;
}
bool IsPlatform(uint32_t actor) {
    if (!InRam(actor) || !PlatformProfile(Profile(actor))) return false;
    const uint32_t state = EnemyState(actor);
    if (state == 0) return true;
    static std::unordered_map<uint32_t, bool> coaster;
    auto it = coaster.find(state);
    if (it == coaster.end()) it = coaster.emplace(state, StateName(state).rfind("daLineTrain_c", 0) == 0).first;
    return !it->second;
}
// A platform's states another game's copy may be put in: not those finding its parent or children
// (set up as it is made, here as there), nor the hidden one (out of its range here).
bool PlatformStateShared(uint32_t id) {
    static std::unordered_map<uint32_t, bool> known;
    auto it = known.find(id);
    if (it != known.end()) return it->second;
    const std::string name = StateName(id);
    bool ok = !name.empty();
    for (const char* no : {"Search", "Parent", "Create", "NoDisp", "Die", "Dead", "Demo"}) {
        if (name.find(no) != std::string::npos) ok = false;
    }
    return known[id] = ok;
}
// Nuts (daNut_c): along the bolt by how fast they spin (+1020), wound up by a player running on them, down by itself.
constexpr uint32_t kProfileNut = 542, kNutSpin = 1020;
bool IsNut(uint32_t actor) { return Profile(actor) == kProfileNut; }
// One steered by a player's remote (tilted, turned): the other game cannot work its moves out by itself, so
// it is sent often.
bool PlatformSteered(uint32_t actor) {
    static std::unordered_map<uint16_t, bool> known;
    const uint16_t profile = Profile(actor);
    auto it = known.find(profile);
    if (it != known.end()) return it->second;
    return known[profile] = profile == kProfileNut || ProfileName(profile).find("REMO") != std::string::npos ||
                            ProfileName(profile).find("LINE_SPIN") != std::string::npos;   // (turned by spinning on it)
}
// Corkscrews (OBJ_SPIN_PARENT): how far up the screw is (+1076), turned by a player spinning on it and unwinding by
// itself: no course of moves by the clock, a value to be told.
constexpr uint32_t kProfileScrew = 572, kScrewValue = 1076, kScrewMost = 1072, kScrewAngle = 258;
bool IsScrew(uint32_t actor) { return Profile(actor) == kProfileScrew; }
// Stretching mushrooms (ELASTIC_KINOKO, on their parent's beat or their own): put where the stage's clock says
// (StretchByClock); never put anywhere by another game's reports, nor into another state (up and down swapped).
constexpr uint32_t kProfileStretchParent = 522, kProfileStretch = 523, kStretchParentId = 1188;
bool IsStretch(uint32_t actor) { const uint16_t p = Profile(actor); return p == kProfileStretchParent || p == kProfileStretch; }
bool OnlyByClock(uint32_t actor) {
    switch (Profile(actor)) {
        case kProfileStretchParent: case kProfileStretch:
        case 320: case 322:   // INTERMITTENT, YOGAN_INTERMITTENT
        case 517: case 518:   // EN_HATENA_BLOCK_LINE, EN_RENGA_BLOCK_LINE: blocks that run along a line (hit: told by the list)
        case 368: case 547: case 548: case 606:   // AC_ROTATION_GHOST_PARENT, AC_ROT_CANNON, AC_ROT_DOKAN_CANNON, AC_WATER_MOVE
            return true;
        default: return false;
    }
}
bool IsPillar(uint32_t actor) { const uint16_t p = Profile(actor); return p >= 179 && p <= 186; }
// Lifts that go while a player stands on them and come back when nobody does (daLiftDownOnBase_c: the ghost houses' great
// blocks, OBJ_MOVE_ON_GHOST). No clock, no age: where one is depends on who stood on it and for how long, and a stand-in
// standing on it does not set it off. Followed like other platforms (by its age, run forward thousands of frames, then
// eased to its runner's place against its own moves) it stood 60 px apart in two games, each player on a block at
// another height and the other one inside it or in the air (8's ghost house, course 6-7). So: the game whose player
// stands on it runs it (its own copy goes, by the game's own rules), and every other game puts its copy where that
// one is, every frame, whatever its own copy would do.
bool GoesWhenRidden(uint32_t actor) {
    static std::unordered_map<uint32_t, bool> known;
    const uint32_t st = EnemyState(actor);
    if (st == 0) return false;
    auto it = known.find(st);
    if (it == known.end()) it = known.emplace(st, StateName(st).rfind("daLiftDownOnBase_c::", 0) == 0).first;
    return it->second;
}
bool RiddenLiftGoes(uint32_t state) {
    static std::unordered_map<uint32_t, bool> known;
    auto it = known.find(state);
    if (it == known.end()) it = known.emplace(state, StateName(state) == "daLiftDownOnBase_c::StateID_Go").first;
    return it->second;
}
// The volcano (daKazanMgr_c) throws its rocks by one of a few lists, picked at random, each from its own screen's edge:
// which list (+980), how far in it (+984), where it began (+996), and its two countdowns (+988, +976).
constexpr uint32_t kProfileVolcano = 345;
bool IsVolcano(uint32_t actor) { return Profile(actor) == kProfileVolcano; }
// The turning ghost-house floors (daRotarionGhostParent_c) grow, wait, shrink, wait: how large (+1108) and how long it
// still waits (+1088) are told, as it never moves itself.
constexpr uint32_t kProfileGhostTurn = 368, kGhostWait = 1088, kGhostSize = 1108;
bool IsGhostTurn(uint32_t actor) { return Profile(actor) == kProfileGhostTurn; }
// Things to carry and throw that are no enemies (daSlideBlock_c, daPowBlock_c, daBlockTaru_c): shared as enemies are.
bool IsThrowable(uint32_t actor) { const uint16_t p = Profile(actor); return p >= 416 && p <= 418; }
// A course's own bubble with an item (daEnHatenaBalloon_c out of a sprite): it floats about inside the screen, each game's own.
bool IsItemBubble(uint32_t actor) { return Profile(actor) == kProfileRevivalBubble; }
// One frame of an actor run by itself: its execute, and for an enemy (dEn_c) the countdowns its pre-execute takes down.
void StepAlone(uint32_t actor, uint32_t fn) {
    if (Memory::Read32(Memory::Read32(actor + 0x60) + 0x24) == 0x80095240u) {   // dEn_c::preExecute
        for (uint32_t off = 1280; off <= 1290; off += 2) {
            if (const uint16_t left = Memory::Read16(actor + off); left != 0) Memory::Write16(actor + off, static_cast<uint16_t>(left - 1));
        }
    }
    GuestCall call;
    call.c->gpr[3] = actor;
    call.Run(fn);
}
// Moved by another actor alone (the screw's parts, a mushroom on its parent's beat): that one is shared.
bool MovedByParent(uint32_t actor) {
    const uint16_t p = Profile(actor);
    if (p >= 573 && p <= 575) return true;
    // Lifts hung on a centre (LIFT_HURIKO, and the hub drawn there): every frame put a fixed way from it, as it is turned.
    // Told by themselves, they were pulled off it, and jumped.
    if (p == 482 || p == 483) return true;
    if (p != kProfileStretch) return false;
    static std::unordered_map<uint32_t, bool> known;
    const uint32_t state = EnemyState(actor);
    auto it = known.find(state);
    if (it == known.end()) {
        const std::string name = StateName(state);
        it = known.emplace(state, name.find("_Parent") != std::string::npos || name.find("_Search") != std::string::npos).first;
    }
    return it->second;
}
// Frames since this copy of a platform was made here (counted from now when first asked).
uint32_t PlatformAge(uint32_t actor) {
    auto it = g.platformBorn.emplace(actor, g.seq).first;
    return g.seq - it->second;
}
// Run a platform forward (its own execute, fBase_c vtable +0x20) the frames its runner's copy is ahead:
// most move by their own count of frames (a turn, a swing, back and forth), made here later than there
// (this player came into the area later): a few hundred frames a frame, till it is where theirs is.
// Find where in its own course of moves our copy of a platform is at its runner's: run forward a frame at
// a time (its execute) until it is where theirs is, going the same way; not found within a minute of
// frames (one that moves by its speed, not its frame count, never comes back), put back as it was (its
// heap block saved first). For platforms whose age is no guide (they stand still out of range, ...).
bool SearchPlatformPhase(uint32_t actor, float tx, float ty, float vx, float vy) {
    const uint32_t vt = InRam(actor) ? Memory::Read32(actor + 0x60) : 0;
    const uint32_t fn = InRam(vt) ? Memory::Read32(vt + 0x20) : 0;
    if (!InRam(fn)) return false;
    uint32_t size = 0x1000;
    if (Memory::Read16(actor - 16) == 0x5544) size = std::min<uint32_t>(Memory::Read32(actor - 12), 0x4000);
    std::vector<uint8_t> saved(size);
    for (uint32_t i = 0; i < size; ++i) saved[i] = Memory::Read8(actor + i);
    auto sameWay = [](float a, float b) {
        if (std::fabs(b) < 0.05f) return std::fabs(a) < 0.05f;
        return (a > 0.0f) == (b > 0.0f) && std::fabs(a) > 0.02f;
    };
    g.applyingRemote = true;
    bool found = false;
    uint32_t n = 0;
    for (; n < 3600 && !found; ++n) {
        const float x0 = RdF(actor + kActPos), y0 = RdF(actor + kActPos + 4);
        StepAlone(actor, fn);
        const float x = RdF(actor + kActPos), y = RdF(actor + kActPos + 4);
        found = std::fabs(x - tx) < 1.5f && std::fabs(y - ty) < 1.5f && sameWay(x - x0, vx) && sameWay(y - y0, vy);
    }
    g.applyingRemote = false;
    if (!found) {
        for (uint32_t i = 0; i < size; ++i) Memory::Write8(actor + i, saved[i]);
    } else {
        auto born = g.platformBorn.find(actor);
        if (born != g.platformBorn.end()) born->second -= n;
    }
    if (g.platformLogs++ < 200) {
        OLOG("online: platform %08X (profile %u): %s\n", actor, Profile(actor),
             found ? ("in step with its runner's after " + std::to_string(n) + " frames run forward").c_str()
                   : "no frame of its own moves is where its runner's is: left as it was");
    }
    return found;
}

void RunPlatformsForward() {
    for (auto it = g.platformAhead.begin(); it != g.platformAhead.end();) {
        const uint32_t actor = it->first;
        const uint32_t vt = InRam(actor) ? Memory::Read32(actor + 0x60) : 0;
        const uint32_t fn = InRam(vt) ? Memory::Read32(vt + 0x20) : 0;
        if (!InRam(fn) || g.platformBorn.count(actor) == 0) { it = g.platformAhead.erase(it); continue; }
        const uint32_t n = std::min<uint32_t>(it->second, 300);
        g.applyingRemote = true;
        for (uint32_t i = 0; i < n; ++i) StepAlone(actor, fn);
        g.applyingRemote = false;
        it->second -= n;
        if (it->second == 0) it = g.platformAhead.erase(it); else ++it;
    }
}

// A boss here starts with its own intro (Kamek grows it: the course music stops, the boss music starts
// at its end), as for one player, and it plays to its end: ended early (the boss put into its runner's
// fight state), the boss music started while the course music was still stopping, and crashed. Past its
// intro (out of the state it first had here), it goes where its runner's is and into its state.
bool BossSettled(uint32_t actor) {
    if (g.bossSettled.count(actor) != 0) return true;
    auto it = g.bossSince.find(actor);
    if (it == g.bossSince.end()) return true;
    const uint32_t now = EnemyState(actor);
    // (One that walks from the first, with no intro at all: Newer's Mega Goomba, 10-6. Its copies walked their own ways,
    // 200 px apart, until each had turned once by itself.)
    if (now != 0 && now == it->second && StateName(now).find("::StateID_Walk") != std::string::npos) {
        g.bossSettled.insert(actor);
        OLOG("online: boss %08X has no intro (%s): it follows its runner from the first\n", actor, StateName(now).c_str());
        return true;
    }
    if (now == 0 || now == it->second) return false;
    const std::string name = StateName(now);   // (some wait for a player first: their intro comes next)
    for (const char* intro : {"Demo", "Intro", "Grow", "Appear", "Enter", "Start", "Kameck", "Magic", "Wait"}) {
        // (Captain Bowser's Wait is his fight: his intro is a state of its own. Hits right after it were not taken.)
        if (Memory::Read32(actor + 0x60) == kCaptainBowserVt && std::strcmp(intro, "Wait") == 0) continue;
        if (name.find(intro) != std::string::npos) return false;
    }
    g.bossSettled.insert(actor);
    OLOG("online: boss %08X past its intro (%s): it follows its runner now\n", actor, StateName(now).c_str());
    return true;
}

bool IceStateName(const std::string& name) {
    return name.size() >= 11 && name.compare(name.size() - 11, 11, "StateID_Ice") == 0;
}
bool IceState(uint32_t id) {
    static std::unordered_map<uint32_t, bool> known;
    auto it = known.find(id);
    if (it != known.end()) return it->second;
    return known[id] = id != 0 && IceStateName(StateName(id));
}

// daIce_c::getParentID: the enemy frozen in a block (its base's parent link, +16 then +16), its id.
uint32_t IceParent(uint32_t ice) {
    const uint32_t node = Memory::Read32(ice + 16);
    if (!InRam(node)) return 0;
    const uint32_t parent = Memory::Read32(node + 16);
    return InRam(parent) ? parent : 0;
}

// The ice blocks an enemy is frozen in: the one seen running with it as its parent (daIce_c::execute),
// else its dIceMng_c's.
template <typename F> void ForEachIce(uint32_t enemy, F&& f) {
    auto it = g.iceByParent.find(Memory::Read32(enemy));
    if (it != g.iceByParent.end()) {
        const uint32_t ice = it->second.ice;
        if (g.seq - it->second.seenAt <= 2 && InRam(ice) && Profile(ice) == kProfileIce && IceParent(ice) == enemy) {
            f(ice);
            return;
        }
        g.iceByParent.erase(it);
    }
    for (uint32_t i = 0; i < 12; ++i) {
        const uint32_t ice = Memory::Read32(enemy + kEnIceMng + kIceMngActors + 4 * i);
        if (InRam(ice) && Profile(ice) == kProfileIce) f(ice);
    }
}

// What is held of a frozen enemy: its (first) ice block, or the enemy itself.
uint32_t HeldPart(uint32_t actor) {
    uint32_t first = 0;
    if (IceState(EnemyState(actor))) ForEachIce(actor, [&](uint32_t ice) { if (first == 0) first = ice; });
    return first != 0 ? first : actor;
}

// daIce_c::setCarry(carrier): the block's carry state, and the carrier's player number at +1476 (what
// calcCarryPos puts it on: daPyMng_c::getPlayer).
constexpr uint32_t kIceCarryState = 0x803759B8u;
constexpr uint32_t kFnIceBreakEffect = 0x8011DF00u;   // daIce_c::breakEffect(): the shatter (sound, pieces)

// An enemy's ice blocks shatter and go (its own death elsewhere). How many there were.
int BreakIceOf(uint32_t enemy) {
    int blocks = 0;
    ForEachIce(enemy, [&](uint32_t ice) {
        GuestCall fx;
        fx.c->gpr[3] = ice;
        fx.Run(kFnIceBreakEffect);
        GuestCall del;
        del.c->gpr[3] = ice;
        del.Run(kFnDeleteRequest);
        ++blocks;
    });
    return blocks;
}
constexpr uint32_t kIceCarrierNumber = 1476;

// Held by our player: the enemy (a shell...) or the ice block it is frozen in.
bool HeldByUs(uint32_t actor) {
    if (!InRam(g.localPlayer)) return false;
    const uint32_t held = Memory::Read32(g.localPlayer + kPyCarrying);
    if (held != 0 && held != 0xFFFFFFFFu && Memory::Read32(actor) == held) return true;
    if (g.ourIce != 0) {   // the block our player picked up: still carried (its carry state), and this one's?
        if (!InRam(g.ourIce) || Profile(g.ourIce) != kProfileIce || EnemyState(g.ourIce) != g.ourIceState) {
            OLOG("online: our player's ice block is out of its hands (state %s)\n",
                 InRam(g.ourIce) ? StateName(EnemyState(g.ourIce)).c_str() : "gone");
            g.ourIce = 0;
        } else if (IceParent(g.ourIce) == actor) {
            return true;
        }
    }
    const int32_t us = Memory::Read8(g.localPlayer + kPyNumber);
    bool ice = false;
    ForEachIce(actor, [&](uint32_t block) {
        ice = ice || (held != 0 && held != 0xFFFFFFFFu && Memory::Read32(block) == held) ||
              (EnemyState(block) == kIceCarryState && static_cast<int32_t>(Memory::Read32(block + kIceCarrierNumber)) == us);
    });
    return ice;
}

// States another game's copy may be put in: not dying (a kill does that), not being carried, eaten
// (those need the player or Yoshi doing it, in that game). Frozen, yes.
// Newer's own enemies (Shy Guys, spinning tops...) die in a state of their own, without the game's mark for it (kEnDead).
bool IsDieState(uint32_t id) {
    static std::unordered_map<uint32_t, bool> known;
    auto it = known.find(id);
    if (it != known.end()) return it->second;
    const std::string name = StateName(id);
    const std::string end = "::StateID_Die";
    return known[id] = name.size() > end.size() && name.compare(name.size() - end.size(), end.size(), end) == 0;
}
bool StateShared(uint32_t id) {
    static std::unordered_map<uint32_t, bool> known;
    auto it = known.find(id);
    if (it != known.end()) return it->second;
    const std::string name = StateName(id);
    bool ok = !name.empty();
    // Damage: a hit taken in another game; here the hit's setup never ran (a 2-10 enemy put into its
    // Damage, then Wait state that way read a bad pointer and crashed).
    for (const char* no : {"Die", "Dead", "Carry", "Eat", "Spit", "Ice", "Hold", "Yoshi", "Freeze", "Demo", "Damage"}) {
        if (name.find(no) != std::string::npos) ok = false;
    }
    // Frozen (an ice ball, theirs or ours): every game's copy freezes, each in its own ice block (the
    // Ice state makes it from the enemy's own size).
    if (IceStateName(name)) ok = true;
    // A mini Goomba going round the player it clings to (daEnBeansKuribo_c, which player at +1556, set by the touch): put
    // into it here, with no player set, the game called through a null player and closed (10-11). It is shown by where
    // its runner's copy is instead.
    if (name.find("daEnBeansKuribo_c::StateID_Around") != std::string::npos) ok = false;
    known[id] = ok;
    return ok;
}

// Whether this (an enemy, or the ice block round one) is in another player's hands, held by its stand-in here.
bool InStandInsHands(uint32_t actor) {
    if (!InRam(actor)) return false;
    for (const Game::HeldThing& h : g.heldBy) {
        if (h.actor == 0 || g.seq - h.seenAt > 10 || !InRam(h.actor) || Profile(h.actor) != h.profile) continue;
        if (h.actor == actor || HeldPart(h.actor) == actor) return true;
    }
    return false;
}

// Stand-in `index` posed: what its player holds there (kEntHeld, reported this last few frames) is put in
// its hands here, as far from it as there; frozen, its ice block with it (the enemy is attached to it).
void PlaceHeldBy(int index) {
    const int slot = ServerSlotOfPuppet(index);
    if (slot < 0 || slot >= kMaxPlayers) return;
    Game::HeldThing& h = g.heldBy[slot];
    if (h.actor == 0) return;
    const uint32_t pa = g.puppets[index].actor;
    if (g.seq - h.seenAt > 10 || !InRam(h.actor) || Profile(h.actor) != h.profile || !g.puppets[index].shown || !InRam(pa)) {
        h = Game::HeldThing();   // (let go of, thrown, broken: it follows its reports again)
        return;
    }
    const uint32_t part = HeldPart(h.actor);
    const float dx = RdF(pa + kActPos) + h.dx - RdF(part + kActPos);
    const float dy = RdF(pa + kActPos + 4) + h.dy - RdF(part + kActPos + 4);
    Memory::WriteFloat32(h.actor + kActPos, RdF(h.actor + kActPos) + dx);
    Memory::WriteFloat32(h.actor + kActPos + 4, RdF(h.actor + kActPos + 4) + dy);
    Memory::WriteFloat32(h.actor + kActSpeed, 0.0f);
    Memory::WriteFloat32(h.actor + kActSpeed + 4, 0.0f);
    if (IceState(EnemyState(h.actor))) {
        ForEachIce(h.actor, [&](uint32_t ice) {
            Memory::WriteFloat32(ice + kActPos, RdF(ice + kActPos) + dx);
            Memory::WriteFloat32(ice + kActPos + 4, RdF(ice + kActPos + 4) + dy);
            Memory::WriteFloat32(ice + kActSpeed, 0.0f);
            Memory::WriteFloat32(ice + kActSpeed + 4, 0.0f);
        });
    }
}

// Whether a place is on some player's screen, or not far off it.
bool PlatformSeen(float x, float y) {
    constexpr float kMore = 200.0f;
    if (NearScreen(x, y, kMore)) return true;
    for (const Game::SlotScreen& s : g.slotScreen) {
        if (!s.here) continue;
        const float left = s.cam[0], top = s.cam[1], width = s.cam[2], height = s.cam[3];
        if (!(width > 1.0f && height > 1.0f)) return true;   // here, but its screen not known
        if (x > left - kMore && x < left + width + kMore && y < top + kMore && y > top - height - kMore) return true;
    }
    return false;
}

// A coin that is as it was made: every game has it alike, and taking it is told on its own. Nothing of it is sent.
bool CoinAtHome(uint64_t key, uint32_t actor) {
    const uint16_t profile = Profile(actor);
    if (profile != 401 && profile != 407) return false;
    const float x = RdF(actor + kActPos), y = RdF(actor + kActPos + 4);
    const uint32_t state = EnemyState(actor);
    const Game::CoinHome& home = g.coinHome.emplace(key, Game::CoinHome{x, y, state}).first->second;
    return std::fabs(x - home.x) < 1.0f && std::fabs(y - home.y) < 1.0f && state == home.state;
}

// Whether an enemy or item we run (a Yoshi is, every frame) is to be told of this frame: when what the others make of our last report
// (its place there, going on at its speed for kEntAhead frames where it did so: kEntGoX/Y) is no longer right, or
// something about it changed; else only now and then. Sets s.flags' kEntGo* and keeps what was told.
bool TellEntity(EntityState& s, bool block, bool boss) {
    using namespace OnlineProto;
    Game::EntSent& t = g.entSent[s.key];
    const bool carried = (s.flags & kEntHeld) != 0;   // (speed is a place then)
    if (!carried && !block && t.wasAt + 1 == g.seq) {
        for (int i = 0; i < 2; ++i) {
            if (std::fabs((s.pos[i] - t.was[i]) - s.speed[i]) < 0.4f) s.flags |= i == 0 ? kEntGoX : kEntGoY;
        }
    }
    t.was[0] = s.pos[0];
    t.was[1] = s.pos[1];
    t.wasAt = g.seq;
    ++g.entFrames;
    const uint32_t since = g.seq - t.at;
    constexpr uint8_t kGo = kEntGoX | kEntGoY;
    bool tell = !t.sent || t.state != s.state || t.gen != s.gen || t.direction != s.direction || ((t.flags ^ s.flags) & ~kGo) != 0;
    const bool changed = tell;
    const bool seen = PlatformSeen(s.pos[0], s.pos[1]);
    float off = 0;   // how far wrong they have it
    if (block) {
        // (only its state goes from game to game)
    } else if (carried) {
        off = std::max(std::fabs(s.speed[0] - t.speed[0]), std::fabs(s.speed[1] - t.speed[1])) * 2.0f;
    } else {
        const float n = static_cast<float>(std::min<double>(since, kEntAhead));
        for (int i = 0; i < 2; ++i) {
            const float v = (t.flags & (i == 0 ? kEntGoX : kEntGoY)) != 0 ? t.speed[i] : 0.0f;
            off = std::max(off, std::fabs(s.pos[i] - (t.pos[i] + v * n)));
        }
    }
    const bool turned = std::abs(static_cast<int16_t>(s.angleY - t.angle)) > 0x600;
    if (!tell && t.again > 0 && since >= 2) {   // (a change goes three times, as one may be lost)
        --t.again;
        tell = true;
    }
    if (!tell) {
        const bool moving = off > 0.05f || std::fabs(s.pos[0] - t.pos[0]) > 0.25f || std::fabs(s.pos[1] - t.pos[1]) > 0.25f;
        const uint32_t every = !seen ? 60u : carried ? 10u : boss ? 5u : moving && !block ? 10u : 30u;
        if (since >= every) tell = true;
        else if (!seen) tell = off > 48.0f && since >= 10;
        else if (boss) tell = off > 0.5f || turned;
        else tell = since >= 2 && (off > 2.0f || turned);
    }
    if (!tell) return false;
    if (changed) t.again = 2;
    t.sent = true;
    for (int i = 0; i < 2; ++i) { t.pos[i] = s.pos[i]; t.speed[i] = s.speed[i]; }
    t.state = s.state;
    t.at = g.seq;
    t.direction = s.direction;
    t.flags = s.flags;
    t.angle = s.angleY;
    t.gen = s.gen;
    t.anim = s.anim;
    t.animRate = s.animRate;
    t.animFrame = s.animFrame;
    g.lastSentFrame[s.key] = g.seq;
    ++g.entReports;
    return true;
}

constexpr uint32_t kActRide = 732;            // dActor_c: dRc_c. +4 its actor, +12 next on the platform, +16/+20 the platform, +48 flags
constexpr uint32_t kRideList = 0x8042A01Cu;   // the first dRide_ctr_c (sda -22116). +4 its actor, +8 next, +16 who is on it,
                                              // +20/+24 its right end, +28/+32 its left end
// A platform's surfaces (some have several), by their order in the list: the same in every game, as each is
// made with its platform.
uint32_t PlatformPart(uint32_t actor, uint32_t part) {
    int left = 400;
    for (uint32_t r = Memory::Read32(kRideList), n = 0; InRam(r) && left-- > 0; r = Memory::Read32(r + 8)) {
        if (Memory::Read32(r + 4) == actor && n++ == part) return r;
    }
    return 0;
}

void TellStep(bool on, uint64_t key, uint32_t part) {
    Event e;
    e.type = kEvShot;   // live only (the server passes it on as one)
    e.course = g.course;
    e.a = static_cast<uint32_t>(g.area) << 24;
    e.b = kStepTag | (on ? 1u : 0u);
    e.c = static_cast<uint32_t>(key >> 32);
    e.d = static_cast<uint32_t>(key);
    e.f = part;
    OnlineClient::SendEvent(e);
}

// Every frame: our player stepping on a platform, or off it, told as it happens (and while on it, said again now
// and then, for one who has just come in).
void StepTick() {
    uint64_t key = 0;
    uint32_t part = 0;
    if (!g.localDead && InRam(g.localPlayer)) {
        const uint32_t yoshi = RideYoshi(g.localPlayer);
        const uint32_t ctr = Memory::Read32((InRam(yoshi) ? yoshi : g.localPlayer) + kActRide + 20);
        // (Looked for in the list, not read as it is: the platform may have gone since.)
        std::unordered_map<uint32_t, uint32_t> parts;
        int left = 400;
        for (uint32_t r = InRam(ctr) ? Memory::Read32(kRideList) : 0; InRam(r) && left-- > 0; r = Memory::Read32(r + 8)) {
            const uint32_t owner = Memory::Read32(r + 4);
            const uint32_t n = parts[owner]++;
            if (r != ctr) continue;
            if (!IsPlatform(owner)) break;
            auto k = g.flagToKey.find(Memory::Read32(owner + kActSpawnFlag));
            auto a = k == g.flagToKey.end() ? g.flagToActor.end() : g.flagToActor.find(k->first);
            if (a != g.flagToActor.end() && a->second == owner) { key = k->second; part = n; }
            break;
        }
    }
    if (key == g.ourStep && part == g.ourStepPart) {
        g.ourStepOff = 0;
        if (key != 0 && g.seq - g.ourStepTold >= 60) { TellStep(true, key, part); g.ourStepTold = g.seq; }
        return;
    }
    if (key == 0 && ++g.ourStepOff < 4) return;   // (it goes down faster than our player falls: on it again at once)
    g.ourStepOff = 0;
    TellStep(key != 0, key != 0 ? key : g.ourStep, part);
    g.ourStep = key;
    g.ourStepPart = part;
    g.ourStepTold = g.seq;
}

void ApplyStep(const Event& e) {
    if (e.slot >= kMaxPlayers || !g.inCourse || g.coop || g.tearingDown || e.course != g.course || (e.a >> 24) != g.area) return;
    Game::Stepped& st = g.stepped[e.slot];
    const uint64_t key = static_cast<uint64_t>(e.c) << 32 | e.d;
    const bool on = (e.b & 1u) != 0;
    if ((!st.told || st.on != on || st.key != key) && g.rideLogs++ < 80) {
        OLOG("online: player %d steps %s platform %012llX\n", e.slot + 1, on ? "on" : "off", static_cast<unsigned long long>(key));
    }
    st = {true, on, on ? key : 0, e.f, g.seq};
}

// A platform another game runs. Ours moves by itself (and by who stands on it here, stand-ins too: see
// StandOnPlatform), so its runner's reports are only checked against: on one that has just come, how far off
// ours is, put right over the next frames. Not dragged along by every report.
constexpr uint32_t kPlatformCheck = 20;
void ShowScrew(uint32_t actor, const Game::Screw& w) {
    Memory::WriteFloat32(actor + kScrewValue, w.shown);
    Memory::Write16(actor + kScrewAngle, static_cast<uint16_t>(static_cast<int32_t>(w.angle)));
}
// A corkscrew about to run: who spins on it (as its own code looks: whoever stands on it, status 43). Stand-ins
// spin too, so that it rises here does not say that our player turns it.
void ScrewRiders(uint32_t actor) {
    Game::Screw& w = g.screws[actor];
    uint32_t node = Memory::Read32(actor + 976);
    for (int n = 0; n < 16 && InRam(node); ++n, node = Memory::Read32(node + 12)) {
        const uint32_t rider = Memory::Read32(node + 4);
        if (!InRam(rider) || Memory::Read8(rider + kActKind) != 1 || !PyStatus(rider, kStSpin)) continue;
        if (rider == g.localPlayer) { w.turnedAt = g.seq; continue; }
        for (int i = 1; i < kMaxPlayers; ++i) {
            if (g.puppets[i].actor != rider) continue;
            const int slot = ServerSlotOfPuppet(i);
            if (slot >= 0 && slot < kMaxPlayers) w.othersAt[slot] = g.seq;
        }
    }
}
// Its parts go by where it is as they run, after its own move: there, one another game runs is where that says.
void ScrewPartRuns() {
    for (const auto& [actor, w] : g.screws) {
        if (w.followed && InRam(actor) && IsScrew(actor)) ShowScrew(actor, w);
    }
}
// What lifts, coins and blocks hang on and turn about. OBJ_CENTER swings: its angle is worked out every frame from how far
// on in its swing it is (+916, a full turn 65536, by +918 a frame), resting (+923 frames) at two places of it. Its angle
// written, everything on it was elsewhere for one frame and back again. OBJ_CENTER2 turns by itself (its angle is its own),
// or goes to an angle (+988, and +986 the next is counted from) when its event comes.
constexpr uint16_t kProfileCentre = 419, kProfileCentre2 = 420;
constexpr float kCentreTold = 1000000.0f;   // (added to what is told: an older build tells 0)
bool IsCentre(uint32_t actor) { const uint16_t p = Profile(actor); return p == kProfileCentre || p == kProfileCentre2; }
struct Swing { float step = 0, rest = 0, round = 0; bool back = false; };
bool SwingOf(uint32_t actor, Swing& w) {
    const int step = static_cast<int16_t>(Memory::Read16(actor + 918));
    if (step == 0) return false;
    w.back = Memory::Read8(actor + 922) != 0;   // (it swings the other way round)
    w.step = std::fabs(static_cast<float>(step));
    w.rest = static_cast<float>(Memory::Read32(actor + 4) >> 12 & 0xF0);
    w.round = 65536.0f / w.step + 2.0f * w.rest;
    return true;
}
// How far on it is, in frames from the beginning of a round.
float SwingAt(const Swing& w, int stepSign, uint16_t phase, uint32_t resting) {
    const uint32_t u = stepSign < 0 ? (0x10000u - phase) & 0xFFFFu : phase;
    // (It rests on coming into another quarter: going back, one past its edge.)
    const uint32_t edge = w.back ? 1u : 0u;
    const int rests = (u >= 0x4000u + edge ? 1 : 0) + (u >= 0xC000u + edge ? 1 : 0);
    return static_cast<float>(u) / w.step + w.rest * static_cast<float>(rests) - static_cast<float>(resting);
}
void FollowCentre(const OnlineClient::RemoteEntity& r, uint32_t actor, float late) {
    if (r.state.speed[0] < kCentreTold) return;
    Game::PlatTrack& t = g.platTrack[r.state.key];
    const bool fresh = !t.seen || r.arrivedMs > t.at + 1.0;
    // Put right at once only while nobody sees it: just come in, or off our screen. Else it goes a little faster or slower.
    const bool atOnce = g.courseFrames < 90 || !NearScreen(RdF(actor + kActPos), RdF(actor + kActPos + 4), 320.0f);
    if (Profile(actor) == kProfileCentre) {
        Swing w;
        if (!SwingOf(actor, w)) return;
        const int step = static_cast<int16_t>(Memory::Read16(actor + 918)), sign = step < 0 ? -1 : 1;
        const uint16_t phase = Memory::Read16(actor + 916);
        const uint32_t resting = Memory::Read8(actor + 923);
        if (fresh) {
            const uint16_t theirs = static_cast<uint16_t>(static_cast<uint32_t>(r.state.speed[0] - kCentreTold));
            const uint32_t rests = static_cast<uint32_t>(std::clamp(r.state.speed[1], 0.0f, 255.0f));
            float off = SwingAt(w, sign, theirs, rests) + late - SwingAt(w, sign, phase, resting);
            off = std::remainder(off, w.round);
            if (atOnce && std::fabs(off) > 2.0f) {
                Memory::Write16(actor + 916, theirs);
                Memory::Write16(actor + 914, theirs);
                Memory::Write8(actor + 923, static_cast<uint8_t>(rests));
                off = late;
            }
            if (std::fabs(off) > 30.0f && g.platformLogs++ < 200) {
                OLOG("online: centre %012llX swings %.0f frames %s player %d's: brought to it bit by bit\n",
                     static_cast<unsigned long long>(r.state.key), std::fabs(off), off > 0.0f ? "behind" : "ahead of", r.slot + 1);
            }
            t.errX = std::fabs(off) < 1.5f ? 0.0f : off;
            t.at = r.arrivedMs;
            t.seen = true;
            return;
        }
        if (std::fabs(t.errX) < 0.05f) return;
        const float more = std::clamp(t.errX * 0.05f, -0.5f, std::fabs(t.errX) > 240.0f ? 1.5f : 0.75f);
        if (resting != 0) {   // (resting: a frame less of it, or one more)
            if (t.errX >= 1.0f) { Memory::Write8(actor + 923, static_cast<uint8_t>(resting - 1)); t.errX -= 1.0f; }
            else if (t.errX <= -1.0f && resting < 255) { Memory::Write8(actor + 923, static_cast<uint8_t>(resting + 1)); t.errX += 1.0f; }
            return;
        }
        const int by = static_cast<int>(std::lround(more * w.step)) * sign;
        const uint16_t to = static_cast<uint16_t>(phase + by);
        if (by == 0 || (to & 0xC000u) != (phase & 0xC000u)) return;   // (where it comes to rest it finds by itself)
        Memory::Write16(actor + 916, to);
        t.errX -= static_cast<float>(by * sign) / w.step;
        return;
    }
    const uint32_t mine = EnemyState(actor);
    uint32_t& other = g.stateMismatch[r.state.key];
    other = r.state.state != 0 && mine != 0 && mine != r.state.state ? other + 1 : 0;
    if (other > 40 && PlatformStateShared(r.state.state)) {
        other = 0;
        PushState(actor, r.state.state);
        return;
    }
    const uint16_t angle = Memory::Read16(actor + kActAngle + 4), told = static_cast<uint16_t>(r.state.animRate);
    if (fresh) {
        if (t.seen) {
            const float frames = std::max(1.0f, static_cast<float>((r.arrivedMs - t.at) / kFrameMs));
            t.turn = static_cast<int>(static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(told - t.angle))) / frames);
        }
        t.angle = told;
        t.at = r.arrivedMs;
        t.seen = true;
        if (other != 0) { t.errX = 0.0f; t.angleBad = 0; return; }
        const bool turning = StateName(mine).find("_Move") != std::string::npos;
        if (!turning) {
            // It goes to an angle: to the same one (told so three times on end: the event may just be on its way).
            t.errX = 0.0f;
            const uint16_t aim = static_cast<uint16_t>(static_cast<uint32_t>(r.state.speed[0] - kCentreTold));
            t.angleBad = aim != Memory::Read16(actor + 988) ? t.angleBad + 1 : 0;
            if (t.angleBad >= 3) {
                Memory::Write16(actor + 988, aim);
                Memory::Write16(actor + 986, static_cast<uint16_t>(static_cast<uint32_t>(r.state.speed[1])));
                t.angleBad = 0;
            }
            return;
        }
        // (How fast it turns, from our own: a report's own few frames say it roughly.)
        const float rate = static_cast<float>(static_cast<int32_t>(Memory::Read32(actor + 976)) >> 12);
        const uint16_t should = static_cast<uint16_t>(told + static_cast<int>(rate * late));
        const int off = static_cast<int16_t>(static_cast<uint16_t>(should - angle));
        if (atOnce && std::abs(off) > 0x100) {
            Memory::Write16(actor + kActAngle + 4, should);
            t.errX = 0.0f;
            return;
        }
        t.errX = std::abs(off) < 0x40 ? 0.0f : static_cast<float>(off);
        return;
    }
    if (std::fabs(t.errX) < 1.0f || other != 0) return;
    const float most = std::max(16.0f, 0.75f * std::fabs(static_cast<float>(static_cast<int32_t>(Memory::Read32(actor + 976)) >> 12)));
    const int by = static_cast<int>(std::lround(std::clamp(t.errX * 0.08f, -most, most)));
    if (by == 0) { t.errX = 0.0f; return; }
    Memory::Write16(actor + kActAngle + 4, static_cast<uint16_t>(angle + by));
    t.errX -= static_cast<float>(by);
}
void FollowRidden(const OnlineClient::RemoteEntity& r, uint32_t actor, double now) {
    g_riddenRunner[r.state.key] = r.state.state;
    Game::PlatTrack& t = g.platTrack[r.state.key];
    if (!t.seen || r.arrivedMs > t.at + 1.0) {   // a report just come: how fast it goes there, from the last two
        if (t.seen) {
            const float frames = static_cast<float>((r.arrivedMs - t.at) / kFrameMs);
            const bool recent = frames >= 1.0f && frames < 25.0f;
            t.vx = recent ? (r.state.pos[0] - t.x) / frames : 0.0f;
            t.vy = recent ? (r.state.pos[1] - t.y) / frames : 0.0f;
        } else {
            t.vx = t.vy = 0.0f;
        }
        t.x = r.state.pos[0];
        t.y = r.state.pos[1];
        t.at = r.arrivedMs;
        t.seen = true;
    }
    const float late = std::clamp(static_cast<float>((now - r.arrivedMs) / kFrameMs), 0.0f, 12.0f);
    const float x = RdF(actor + kActPos), y = RdF(actor + kActPos + 4);
    const float dx = t.x + t.vx * late - x, dy = t.y + t.vy * late - y;
    if (std::fabs(dx) < 0.05f && std::fabs(dy) < 0.05f) return;
    // (Far off and not to be seen: there at once. In sight: a few px a frame, more than it ever goes by itself.)
    const bool jump = (std::fabs(dx) > 48.0f || std::fabs(dy) > 48.0f) && !(g.courseFrames >= 90 && NearScreen(x, y, 96.0f));
    const float most = jump ? 1e9f : 5.0f;
    Memory::WriteFloat32(actor + kActPos, x + std::clamp(dx, -most, most));
    Memory::WriteFloat32(actor + kActPos + 4, y + std::clamp(dy, -most, most));
}
void FollowPlatform(const OnlineClient::RemoteEntity& r, uint32_t actor, double now) {
    if (MovedByParent(actor)) return;
    if (GoesWhenRidden(actor)) { FollowRidden(r, actor, now); return; }
    if (IsScrew(actor)) {
        // Between reports it goes on as fast as it went there, and is brought to where it should be bit by bit. Our
        // copy's own moves do not count (ShowScrew): it rises here a little before or after it does there.
        Game::Screw& w = g.screws[actor];
        const float most = RdF(actor + kScrewMost), target = r.state.speed[0], rate = std::clamp(r.state.speed[1], -1.0f, 1.0f);
        if (!std::isfinite(target) || !std::isfinite(rate)) return;
        const float low = std::min(0.0f, most), high = std::max(0.0f, most);
        const float ago = std::clamp(static_cast<float>((now - r.arrivedMs) / kFrameMs), 0.0f, 10.0f);
        const float to = std::clamp(target + rate * ago, low, high);
        if (!w.followed) {   // ours till now: on from where it is
            w.shown = RdF(actor + kScrewValue);
            w.angle = static_cast<float>(Memory::Read16(actor + kScrewAngle));
            w.angleRate = 0.0f;
            w.toldAt = 0.0;
            w.followed = true;
        }
        w.shown = std::clamp(w.shown + rate, low, high);
        w.shown += (to - w.shown) * (std::fabs(to - w.shown) > 64.0f ? 0.35f : 0.12f);
        if (std::fabs(to - w.shown) < 0.05f) w.shown = to;
        const uint16_t told = static_cast<uint16_t>(r.state.angleY);
        if (w.toldAt == 0.0 || r.arrivedMs > w.toldAt + 1.0) {
            if (w.toldAt != 0.0) {
                const float frames = std::max(1.0f, static_cast<float>((r.arrivedMs - w.toldAt) / kFrameMs));
                w.angleRate += (static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(told - w.toldAngle))) / frames - w.angleRate) * 0.5f;
            }
            w.toldAngle = told;
            w.toldAt = r.arrivedMs;
        }
        const float turning = rate != 0.0f ? w.angleRate : 0.0f;
        w.angle += turning;
        const uint16_t is = static_cast<uint16_t>(static_cast<int32_t>(w.angle));
        const uint16_t should = static_cast<uint16_t>(told + static_cast<int32_t>(turning * ago));
        w.angle = static_cast<float>(is) + static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(should - is))) * 0.12f;
        ShowScrew(actor, w);
        return;
    }
    const float late = static_cast<float>((now - r.arrivedMs) / kFrameMs);
    // The stage's frame count there (now) against ours: many platforms are where that count puts
    // them (made at the same time or not), and each game counts from when it came into the course.
    // Behind, ours goes to theirs; ahead, we run it (the other game then takes our count).
    {
        const float theirsC = r.state.animFrame + late;
        const float oursC = static_cast<float>(Memory::Read32(kStageFrames));
        if (theirsC > oursC + 3.0f) {
            Memory::Write32(kStageFrames, static_cast<uint32_t>(theirsC + 0.5f));
            if (theirsC > oursC + 30.0f && g.platformLogs++ < 100) {
                OLOG("online: stage frame count %.0f -> %.0f (player %d's: their platforms' place)\n", oursC, theirsC,
                     r.slot + 1);
            }
        } else if (oursC > theirsC + 30.0f) {
            g.platformOlder.insert(r.state.key);
        }
    }
    if (IsStretch(actor)) return;   // (by the clock alone: StretchByClock)
    // The giant skewers (EN_BIGPILE_*) go out and back on a beat of their own. Nothing of them is written: put by their
    // age and then pushed to their runner's place, another game's copy was 100 to 250 px off for seconds, jerked, and came
    // out further than a skewer ever goes (four players in a castle, 5-25). Left alone each is smooth and never out of
    // its reach, and games whose players came to it together have it on the same frame. A game that came to it at another
    // time has it at another point of its beat, for as long as it stays in range: OPEN. (What sets the beat was not found:
    // run a frame at a time by itself it stands still; with the stage's frame count going up it moves, and passes exactly
    // through the places its runner told of some hundred frames on; but that count is the same in every game, nothing in
    // the actor's own memory holds the difference, and run on that many frames it is back where it was a frame later.)
    if (IsPillar(actor)) return;
    // Its age there (now) against ours (16 bits): younger here, run forward to it (once); older
    // here, ours is the one further on: we run it (the other game runs its copy forward).
    // (a copy being run forward counts as where it will be: its made-at frame is moved back already)
    const uint16_t ours16 = static_cast<uint16_t>(PlatformAge(actor));
    const float ours = static_cast<float>(PlatformAge(actor));
    const float theirs = ours + static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(r.state.anim - ours16))) + late;
    if (IsVolcano(actor)) {
        // Each report once, by volcano: with one note of the last report for them all, two of them in an area (8-1 of the
        // disc's game) had each other's taken for new every frame, and a report gone stale (its countdown run out by
        // then) threw a rock a frame until the next one: some forty rocks here for each one there.
        static std::unordered_map<uint64_t, double> taken;
        double& at = taken[r.state.key];
        if (at == r.arrivedMs) return;
        at = r.arrivedMs;
        if (r.state.state != 0 && EnemyState(actor) != r.state.state) PushState(actor, r.state.state);
        const uint32_t packed = static_cast<uint16_t>(r.state.angleY);
        Memory::Write32(actor + 980, packed >> 8);
        Memory::Write32(actor + 984, packed & 0xFF);
        Memory::Write32(actor + 996, r.state.direction);
        // (A countdown at rest there, 0, stays at rest here.)
        const auto left = [&](float theirs) { return theirs <= 0.0f ? 0u : static_cast<uint32_t>(std::max(1.0f, theirs - late)); };
        Memory::Write32(actor + 988, left(r.state.speed[0]));
        Memory::Write32(actor + 976, left(r.state.speed[1]));
        return;
    }
    if (IsGhostTurn(actor)) {
        auto& seen = g.ghostTurn[r.state.key];
        if (seen.first == r.arrivedMs) return;
        seen.first = r.arrivedMs;
        const bool other = r.state.state != 0 && EnemyState(actor) != r.state.state;
        seen.second = other ? seen.second + 1 : 0;
        const float left = std::max(0.0f, r.state.speed[0] - late), mine = static_cast<float>(static_cast<int32_t>(Memory::Read32(actor + kGhostWait)));
        // (One report in another state: it is just changing. Twice on end: another part of its round.)
        if (seen.second < 2 && (other || left <= 0.0f || std::fabs(left - mine) <= 4.0f)) return;
        if (other) {
            PushState(actor, r.state.state);
            Memory::WriteFloat32(actor + kGhostSize, r.state.speed[1]);
            if (g.platformLogs++ < 200) OLOG("online: turning floor %012llX put where player %d's is\n", static_cast<unsigned long long>(r.state.key), r.slot + 1);
        }
        seen.second = 0;
        Memory::Write32(actor + kGhostWait, static_cast<uint32_t>(left));
        return;
    }
    if (IsCentre(actor)) { FollowCentre(r, actor, late); return; }   // (its age says nothing)
    if (theirs > ours + (IsPillar(actor) || OnlyByClock(actor) ? 3.0f : 20.0f)) {
        const uint32_t n = std::min<uint32_t>(static_cast<uint32_t>(theirs - ours), 36000u);
        g.platformAhead[actor] += n;
        g.platformBorn[actor] -= n;
        if (g.platformLogs++ < 100) {
            OLOG("online: platform %012llX (profile %u) %u frames behind player %d's: run forward\n",
                 static_cast<unsigned long long>(r.state.key), Profile(actor), n, r.slot + 1);
        }
    } else if (ours > theirs + (OnlyByClock(actor) ? 20.0f : 60.0f)) {   // (nothing else puts these right)
        g.platformOlder.insert(r.state.key);
    }
    if (OnlyByClock(actor)) return;
    Game::PlatTrack& t = g.platTrack[r.state.key];
    const bool steered = PlatformSteered(actor);
    float x = RdF(actor + kActPos), y = RdF(actor + kActPos + 4);
    // Does our writing it stay (it goes on from where it is), or do its own moves put it back?
    if (t.wrote && std::fabs(t.offX) + std::fabs(t.offY) > 0.6f) {
        const float kept = std::fabs(x - t.lastX - t.vx) + std::fabs(y - t.lastY - t.vy);
        const float back = std::fabs(x - (t.lastX - t.offX) - t.vx) + std::fabs(y - (t.lastY - t.offY) - t.vy);
        t.fixed = std::clamp(t.fixed + (back < kept ? 1 : -1), -4, 4);
    }
    const bool fixed = t.fixed > 0;
    const uint16_t angle = Memory::Read16(actor + kActAngle + 4), theirAngle = static_cast<uint16_t>(r.state.animRate);
    if (!t.seen || r.arrivedMs > t.at + 1.0) {   // a report just come
        if (t.seen) {
            const float frames = std::max(1.0f, static_cast<float>((r.arrivedMs - t.at) / kFrameMs));
            t.vx = (r.state.pos[0] - t.x) / frames;
            t.vy = (r.state.pos[1] - t.y) / frames;
            t.turn = static_cast<int>(static_cast<int16_t>(static_cast<uint16_t>(theirAngle - t.angle)) / frames);
        }
        t.x = r.state.pos[0];
        t.y = r.state.pos[1];
        t.angle = theirAngle;
        t.at = r.arrivedMs;
        t.seen = true;
        if (IsNut(actor)) Memory::Write16(actor + kNutSpin, static_cast<uint16_t>(r.state.angleY));
        const float dx = t.x + r.state.speed[0] * late - x, dy = t.y + r.state.speed[1] * late - y;
        const bool there = std::fabs(dx) < 1.5f && std::fabs(dy) < 1.5f;
        t.errX = there ? 0.0f : dx;
        t.errY = there ? 0.0f : dy;
        if (static int liftLogs = 0; (std::fabs(dx) > 24.0f || std::fabs(dy) > 24.0f) && liftLogs++ < 600) {
            OLOG("online: platform %012llX (profile %u) off by %.1f,%.1f: here %.1f,%.1f there %.1f,%.1f speed %.2f,%.2f (ours %.2f,%.2f) late %.1f fixed %d off %.1f,%.1f v %.2f,%.2f steered %d from player %d\n",
                 static_cast<unsigned long long>(r.state.key), Profile(actor), dx, dy, x, y, t.x, t.y, r.state.speed[0], r.state.speed[1],
                 RdF(actor + kActSpeed), RdF(actor + kActSpeed + 4), late, t.fixed, t.offX, t.offY, t.vx, t.vy, steered ? 1 : 0, r.slot + 1);
        }
        // Well off again and again (its age was no guide, and it does not stay where it is put): found by
        // running it forward, once.
        const bool off = std::fabs(dx) > 16.0f || std::fabs(dy) > 16.0f;
        t.bad = off && g.platformAhead.count(actor) == 0 ? t.bad + 1 : 0;
        if (t.bad >= 4 && t.searched == 0 && !steered && Profile(actor) != 372) {   // (not a wrench: it ends by itself)
            t.searched = g.seq;
            t.bad = 0;
            if (SearchPlatformPhase(actor, t.x, t.y, t.vx, t.vy)) { t.errX = t.errY = t.offX = t.offY = 0.0f; t.wrote = false; return; }
        }
        // Which way it goes, and how it is turned: only when wrong twice on end (it may just be turning round).
        const bool speedOff = std::fabs(RdF(actor + kActSpeed) - r.state.speed[0]) > 0.25f ||
                              std::fabs(RdF(actor + kActSpeed + 4) - r.state.speed[1]) > 0.25f ||
                              Memory::Read8(actor + kActDirection) != r.state.direction;
        t.speedBad = speedOff ? t.speedBad + 1 : 0;
        if (speedOff && (steered || t.speedBad >= 2)) {
            Memory::WriteFloat32(actor + kActSpeed, r.state.speed[0]);
            Memory::WriteFloat32(actor + kActSpeed + 4, r.state.speed[1]);
            Memory::Write8(actor + kActDirection, r.state.direction);
            t.speedBad = 0;
        }
        const int turnOff = std::abs(static_cast<int>(static_cast<int16_t>(static_cast<uint16_t>(theirAngle - angle))));
        t.angleBad = turnOff > std::max(0x300, 12 * std::abs(t.turn)) ? t.angleBad + 1 : 0;
        if (steered || t.angleBad >= 2) {
            Memory::Write16(actor + kActAngle + 4, theirAngle);
            t.angleBad = 0;
        }
    }
    // Far off: there at once, but never on our screen, nor under our player (it was gone from under their feet).
    const bool watched = g.ourStep == r.state.key || (g.courseFrames >= 90 && NearScreen(x, y, 64.0f));
    const bool jump = !watched && (std::fabs(t.errX) > 96.0f || std::fabs(t.errY) > 96.0f);
    const float part = jump ? 1.0f : steered ? 0.35f : 0.12f;
    const float most = !watched ? 1e9f : g.ourStep == r.state.key ? 2.0f : 6.0f;
    if (fixed) {
        t.offX += std::clamp((t.errX - t.offX) * part, -most, most);
        t.offY += std::clamp((t.errY - t.offY) * part, -most, most);
    } else {
        t.offX = std::clamp(t.errX * part, -most, most);
        t.offY = std::clamp(t.errY * part, -most, most);
        t.errX -= t.offX;
        t.errY -= t.offY;
    }
    if (std::fabs(t.offX) > 0.01f || std::fabs(t.offY) > 0.01f) {
        x += t.offX;
        y += t.offY;
        Memory::WriteFloat32(actor + kActPos, x);
        Memory::WriteFloat32(actor + kActPos + 4, y);
        t.lastX = x;
        t.lastY = y;
        t.wrote = true;
    } else {
        t.wrote = false;
    }
    // Its state: ours comes to it by itself (whoever stands on it does so here too, a moment later). Put into
    // it only when ours has been in another for a while.
    const uint32_t mine = EnemyState(actor);
    uint32_t& mismatch = g.stateMismatch[r.state.key];
    mismatch = r.state.state != 0 && mine != 0 && mine != r.state.state ? mismatch + 1 : 0;
    // (Our player on it: what it does under them is right here; the other game sees them on it a moment later.)
    if (g.ourStep == r.state.key) mismatch = 0;
    if (mismatch <= 40 || !PlatformStateShared(r.state.state)) return;
    mismatch = 0;
    GuestCall change;
    change.c->gpr[3] = actor + kActStateMgr;
    change.c->gpr[4] = r.state.state;
    g.applyingRemote = true;
    change.Run(Memory::Read32(Memory::Read32(actor + kActStateMgr) + 24));
    g.applyingRemote = false;
    if (g.stateLogs++ < 300) {
        OLOG("online: platform %012llX (profile %u) %s -> %s, as in player %d's game\n",
             static_cast<unsigned long long>(r.state.key), Profile(actor), StateName(mine).c_str(),
             StateName(r.state.state).c_str(), r.slot + 1);
    }
}

// A stand-in on a platform counts as standing on it: linked to it as the game links a player (dRc_c, in the
// player at +732, into the platform's dRide_ctr_c list, done after a player's own moves, which stand-ins do not
// run). The platform then sinks, tips, falls or sets off here as it does there, by itself.
void StandOnPlatform(int index, uint32_t a, const PlayerState& s) {
    Game::StandIn& on = g.standOn[index];
    const uint32_t rc = a + kActRide;
    const Puppet& pp = g.puppets[index];
    const uint32_t before = on.on;
    on.on = 0;
    if (Memory::Read32(rc + 4) != a || pp.dead || pp.headOf >= 1 || index == g.carriedPuppet ||
        g.tearingDown) {
        on.steady = 0;
        return;
    }
    // As its game says (it steps on here as soon as we hear of it, however its place compares); not said for a
    // while, or never (a platform with no place of its own in the course): by where it stands.
    const int slot = ServerSlotOfPuppet(index);
    const Game::Stepped* st = slot >= 0 && slot < kMaxPlayers ? &g.stepped[slot] : nullptr;
    const auto link = [&](uint32_t ctr) {
        on.on = ctr;
        Memory::Write8(rc + 48, Memory::Read8(rc + 48) | 4u);   // (not moved with it: its place is its game's)
        for (uint32_t n = Memory::Read32(ctr + 16), i = 0; InRam(n) && i < 32; n = Memory::Read32(n + 12), ++i) {
            if (n == rc) return;   // on it still
        }
        Memory::Write32(rc + 16, ctr);
        Memory::Write32(rc + 20, ctr);
        Memory::Write32(rc + 12, Memory::Read32(ctr + 16));
        Memory::Write32(ctr + 16, rc);
    };
    if (st != nullptr && st->told && st->on && g.seq - st->at < 150) {
        auto f = g.keyToFlag.find(st->key);
        auto o = f == g.keyToFlag.end() ? g.flagToActor.end() : g.flagToActor.find(f->second);
        if (o != g.flagToActor.end() && InRam(o->second)) {
            const uint32_t ctr = PlatformPart(o->second, st->part);
            if (ctr != 0 && !PlatformSteered(o->second)) { link(ctr); return; }
        }
    }
    if (!pp.riding && (s.autoFlags & kAutoOnGround) == 0) { on.steady = 0; return; }
    const float x = RdF(a + kActPos), y = RdF(a + kActPos + 4);
    uint32_t best = 0;
    float bestDy = 0.0f, bestOff = 1e9f;
    int left = 400;
    for (uint32_t r = Memory::Read32(kRideList); InRam(r) && left-- > 0; r = Memory::Read32(r + 8)) {
        const float x0 = RdF(r + 28), x1 = RdF(r + 20);
        if (!(x > x0 - 6.0f && x < x1 + 6.0f)) continue;
        const float width = x1 - x0;
        const float at = width > 1.0f ? std::clamp((x - x0) / width, 0.0f, 1.0f) : 0.0f;
        const float dy = y - (RdF(r + 32) + (RdF(r + 24) - RdF(r + 32)) * at);
        // (Theirs is shown a little late, the platform here is not. On a Yoshi, the seat is higher up.)
        const float reach = r == before ? 24.0f : 14.0f;
        if (dy < -reach || dy > (pp.riding ? 40.0f : reach)) continue;
        const float off = std::fabs(dy) - (r == before ? 4.0f : 0.0f);
        if (off >= bestOff || !IsPlatform(Memory::Read32(r + 4)) || PlatformSteered(Memory::Read32(r + 4))) continue;
        // One of the course's own: its game would have said so.
        if (g.flagToKey.count(Memory::Read32(Memory::Read32(r + 4) + kActSpawnFlag)) != 0) continue;
        best = r;
        bestDy = dy;
        bestOff = off;
    }
    if (best == 0) { on.steady = 0; return; }
    // (A rider is always said to be on the ground: only once it has kept its height over it.)
    on.steady = best == before || !pp.riding || std::fabs(bestDy - on.dy) < 1.0f ? on.steady + 1 : 0;
    on.dy = bestDy;
    if (pp.riding && best != before && on.steady < 4) return;
    link(best);
    if (best != before && g.rideLogs++ < 80) {
        OLOG("online: player %d stands on platform profile %u here too (%.1f over it)\n", ServerSlotOfPuppet(index) + 1,
             Profile(Memory::Read32(best + 4)), bestDy);
    }
}

constexpr uint32_t kProfileCloud = 328;       // EN_CLOUD: puffs each game clears by its players (stand-ins too)
constexpr uint32_t kProfileCliffDonut = 469, kCliffDonutWaits = 0x80B13558u, kCliffDonutFalls = 0x80B13598u;

// Whether our copy of an enemy may go into its runner's state now, and what the hit that put it there would have
// set here too (there was none: only the state is told).
constexpr uint32_t kMechaSleep = 0x80B18960u, kMechaSlide = 0x80B189E0u, kFnMechaFold = 0x80A649C0u;
constexpr uint32_t kVtHitIce = 308;
// Still finding what it hangs on or turns with (a coin on a lift...), as it was just made: left alone till it has. Put to
// another game's state before that, it never took hold: the lift went, the coin stayed.
bool FindsItsParent(uint32_t state) {
    if (state == 0) return false;
    static std::unordered_map<uint32_t, bool> known;
    auto it = known.find(state);
    if (it != known.end()) return it->second;
    const std::string name = StateName(state);
    return known[state] = name.find("::StateID_Serch") != std::string::npos || name.find("::StateID_SearchID") != std::string::npos ||
                          name.find("::StateID_Searchparent") != std::string::npos;
}
// A Paragoomba (daEnPataKuribo_c) has its wings by a flag of its own (+2272), taken off only by the stomp in the game it
// happens in (0x80A81C80: the flag, the wings dropped by its vtable +724, then a Goomba's walk). Followed by its state
// alone, it walked as a Goomba with its wings on, and went back to hopping at its next turn; made the runner then, its
// wings were back in every game. Now the wings come off here as its runner's copy walks as a Goomba, and one without
// wings is never put back into a winged state.
constexpr uint16_t kProfileParaGoomba = 52;
constexpr uint32_t kParaGoombaWings = 2272;
bool WingsAsThere(uint32_t actor, uint32_t to) {
    if (Profile(actor) != kProfileParaGoomba) return true;
    const std::string name = StateName(to);
    const bool winged = Memory::Read32(actor + kParaGoombaWings) != 0;
    const bool hops = name.find("daEnPataKuribo_c::") != std::string::npos;
    if (!winged) return !hops;
    if (name.find("daEnKuriboBase_c::StateID_Walk") == std::string::npos && name.find("daEnKuriboBase_c::StateID_Turn") == std::string::npos) return true;
    Memory::Write32(actor + kParaGoombaWings, 0);
    GuestCall drop;
    drop.c->gpr[3] = actor;
    drop.Run(Memory::Read32(Memory::Read32(actor + 0x60) + 724));
    OLOG("online: Paragoomba %08X loses its wings, as in its runner's game\n", actor);
    return true;
}
bool ReadyForState(uint32_t actor, uint32_t now, uint32_t to, bool again) {
    if (FindsItsParent(now) || FindsItsParent(to)) return false;
    if (!WingsAsThere(actor, to) || IsThrownShot(Profile(actor))) return false;
    // Dying here (Newer's Shy Guys go on dying for a while): a report from just before does not bring it back.
    if (IsDieState(now) && !IsBoss(actor)) return false;
    if (Profile(actor) == kProfileSpike) {
        // Throwing: made to start once for each throw there (again, it had a second ball in its hands), and let finish
        // (pulled out of it, the ball in its hands dropped).
        const uint32_t rock = SpikesRock(actor);
        if (now == kSpikeAttack && rock != 0) return false;
        if (to == kSpikeAttack && (again || rock != 0)) return false;
        return true;
    }
    if (IceState(to)) {
        // Some keep the state they were in as the ice ball hits them, to go back to: without it, a jump to 0.
        const uint32_t vt = Memory::Read32(actor + 0x60);
        const uint32_t hit = InRam(vt) ? Memory::Read32(vt + kVtHitIce) : 0;
        if (hit == 0x80A62550u) Memory::Write32(actor + 1800, now);          // daEnManholeChoropu_c
        if (hit == 0x809DAF00u) {                                             // (its animation's speed as well)
            Memory::Write32(actor + 2160, now);
            Memory::WriteFloat32(actor + 2164, 1.0f);
        }
        return true;
    }
    if ((to == kMechaSleep || to == kMechaSlide) && Memory::Read8(actor + 1532) != 1) {   // folded up: the stomp does it
        GuestCall fold;
        fold.c->gpr[3] = actor;
        fold.Run(kFnMechaFold);
        return true;
    }
    if (IsBobomb(actor) && to != kBombExplode && static_cast<int32_t>(Memory::Read32(actor + 1516)) < 0) {
        const std::string name = StateName(to);   // lit by the stomp: unlit, its count was over at once
        const std::string is = name.substr(name.find("StateID_") == std::string::npos ? 0 : name.find("StateID_") + 8);
        if (is == "Sleep" || is == "Slide" || is == "Kick" || is == "KickBom") {
            Memory::Write32(actor + 1516, 240);
            GuestCall frame;
            frame.c->gpr[3] = actor + 1472;
            frame.c->gpr[4] = 0;
            frame.c->fpr[1].d = 0.0;
            frame.Run(0x801662F0u);
        }
    }
    return true;
}

// Spike Tops (daEnTogeMet_c) walk round what they cling to, by which of its sides they are on (kept beside the
// actor's place). Given the speed and direction of another game's copy, on another side, one walked off into the
// air, took its block for broken and broke up (DieBreak), was put back to walking, broke up again, and so on. All
// walk the same way from the same place: each game's walks by itself, run forward to the one furthest on.
// Water plants (EN_WATERPAKKUN) blow their ball up and down by the clock and by where the ball is: the two are run
// forward together. Put into another game's state at every turn, the plant lost its ball's beat.
constexpr uint32_t kProfileSpikeTop = 87, kProfileWaterPlant = 332, kWaterPlantBall = 1520;
bool WalksByAge(uint32_t actor) { const uint16_t p = Profile(actor); return p == kProfileSpikeTop || p == kProfileWaterPlant; }
uint32_t WaterPlantBall(uint32_t actor) {
    if (Profile(actor) != kProfileWaterPlant) return 0;
    GuestCall find;
    find.c->gpr[3] = Memory::Read32(actor + kWaterPlantBall);
    const uint32_t ball = find.c->gpr[3] != 0 ? find.Run(0x80162D00u) : 0;   // fManager_c::searchBaseByID
    return InRam(ball) && InRam(Memory::Read32(ball + 0x60)) ? ball : 0;
}
void FollowSpikeTop(const OnlineClient::RemoteEntity& r, uint32_t actor, double now) {
    const float late = static_cast<float>((now - r.arrivedMs) / kFrameMs);
    const int16_t apart = static_cast<int16_t>(static_cast<uint16_t>(r.state.angleY) - static_cast<uint16_t>(PlatformAge(actor)));
    const float behind = static_cast<float>(apart) + late;
    if (behind < -60.0f) { g.platformOlder.insert(r.state.key); return; }   // ours is further on: ours to run
    if (behind < 4.0f || Memory::Read8(actor + kEnDead) != 0) return;
    const uint32_t vt = Memory::Read32(actor + 0x60);
    const uint32_t fn = InRam(vt) ? Memory::Read32(vt + 0x20) : 0;
    if (!InRam(fn)) return;
    const uint32_t n = std::min<uint32_t>(static_cast<uint32_t>(behind), 300u);
    const uint32_t from = EnemyState(actor);
    const bool was = g.applyingRemote;
    g.applyingRemote = true;
    uint32_t done = 0;
    while (done < n && g.platformBorn.count(actor) != 0 && Memory::Read8(actor + kEnDead) == 0) {   // (till it goes, if it does)
        StepAlone(actor, fn);
        if (const uint32_t ball = WaterPlantBall(actor); ball != 0) {
            GuestCall with;
            with.c->gpr[3] = ball;
            with.Run(Memory::Read32(Memory::Read32(ball + 0x60) + 0x20));
        }
        ++done;
    }
    g.applyingRemote = was;
    auto born = g.platformBorn.find(actor);
    if (born != g.platformBorn.end()) born->second -= done;
    if (done > 20 && g.platformLogs++ < 200) {
        OLOG("online: enemy %012llX (profile %u) run forward %u of %.0f frames to player %d's (%s)\n", static_cast<unsigned long long>(r.state.key), Profile(actor),
             done, behind, r.slot + 1, StateName(from).c_str());
    }
}

void SyncEntities(const OnlineClient::View& view) {
    if (view.localSlot < 0 || !InRam(g.localPlayer)) return;
    std::vector<EntityState> out;
    auto offer = [&](uint64_t key, uint32_t actor, uint32_t state, uint8_t flags) {
        EntityState s;
        s.key = key;
        s.pos[0] = RdF(actor + kActPos);
        s.pos[1] = RdF(actor + kActPos + 4);
        s.speed[0] = RdF(actor + kActSpeed);
        s.speed[1] = RdF(actor + kActSpeed + 4);
        s.direction = Memory::Read8(actor + kActDirection);
        s.angleY = static_cast<int16_t>(Memory::Read16(actor + kActAngle + 2));
        if (WalksByAge(actor)) s.angleY = static_cast<int16_t>(static_cast<uint16_t>(PlatformAge(actor)));   // how far on it is
        s.state = state;
        s.flags = flags;
        if ((flags & kEntHeld) != 0) {   // in our player's hands: where from it (the others keep it on our stand-in)
            const uint32_t part = HeldPart(actor);   // (frozen: its ice block, what is in the hands)
            s.speed[0] = RdF(part + kActPos) - RdF(g.localPlayer + kActPos);
            s.speed[1] = RdF(part + kActPos + 4) - RdF(g.localPlayer + kActPos + 4);
        }
        {
            auto gen = g.entityGen.find(key);
            s.gen = gen == g.entityGen.end() ? 0 : gen->second;
        }
        if (Profile(actor) == kProfileYoshi) {   // its animation, for the others to show it as here
            const uint32_t mdl = Memory::Read32(actor + kYoshiMdl);
            if (InRam(mdl)) {
                s.anim = static_cast<uint16_t>(Memory::Read32(mdl + kMdlAnm));
                GuestCall f;
                f.c->gpr[3] = mdl + kMdlBanm;
                if (BanmOk(f.c->gpr[3])) f.Run(kFnBanmGetFrame); else f.c->fpr[1].d = 0.0;
                s.animFrame = static_cast<float>(f.c->fpr[1].d);
                GuestCall rt;
                rt.c->gpr[3] = mdl + kMdlBanm;
                if (BanmOk(rt.c->gpr[3])) rt.Run(kFnBanmGetRate); else rt.c->fpr[1].d = 0.0;
                s.animRate = static_cast<int16_t>(std::clamp(rt.c->fpr[1].d * 256.0, -32000.0, 32000.0));
                if (g.traceProfile == 3 && g.seq % 20 == 0) {
                    OLOG("online: Yoshi sent: anim %u frame %.1f rate %.2f\n", s.anim, s.animFrame, s.animRate / 256.0);
                    const uint32_t me = g.localPlayer;
                    OLOG("online: seat there: rider %.1f,%.1f,%.1f b840 %u | yoshi %.1f,%.1f,%.1f b840 %u\n", RdF(me + kActPos),
                         RdF(me + kActPos + 4), RdF(me + kActPos + 8), Memory::Read8(me + 840), RdF(actor + kActPos),
                         RdF(actor + kActPos + 4), RdF(actor + kActPos + 8), Memory::Read8(actor + 840));
                }
            }
        }
        uint32_t tilt = 0;
        if ((flags & kEntPlatform) != 0) {   // a platform: its z angle (turning, tilting), its age, the stage's frame count
            s.anim = static_cast<uint16_t>(PlatformAge(actor));
            s.animRate = static_cast<int16_t>(Memory::Read16(actor + kActAngle + 4));
            s.animFrame = static_cast<float>(Memory::Read32(kStageFrames));
            tilt = static_cast<uint16_t>(s.animRate);
        }
        if ((flags & kEntPlatform) != 0 && IsNut(actor)) s.angleY = static_cast<int16_t>(Memory::Read16(actor + kNutSpin));
        if ((flags & kEntPlatform) != 0 && IsVolcano(actor)) {
            s.angleY = static_cast<int16_t>((Memory::Read32(actor + 980) & 0x7F) << 8 | (Memory::Read32(actor + 984) & 0xFF));
            s.direction = static_cast<uint8_t>(Memory::Read32(actor + 996));
            s.speed[0] = static_cast<float>(static_cast<int32_t>(Memory::Read32(actor + 988)));
            s.speed[1] = static_cast<float>(static_cast<int32_t>(Memory::Read32(actor + 976)));
        }
        if ((flags & kEntPlatform) != 0 && IsCentre(actor)) {
            const bool swings = Profile(actor) == kProfileCentre;
            s.speed[0] = kCentreTold + static_cast<float>(Memory::Read16(actor + (swings ? 916 : 988)));
            s.speed[1] = static_cast<float>(swings ? Memory::Read8(actor + 923) : Memory::Read16(actor + 986));
        }
        if ((flags & kEntPlatform) != 0 && IsGhostTurn(actor)) {
            s.speed[0] = static_cast<float>(static_cast<int32_t>(Memory::Read32(actor + kGhostWait)));
            s.speed[1] = RdF(actor + kGhostSize);
        }
        const bool screw = (flags & kEntPlatform) != 0 && IsScrew(actor);
        if (screw) { s.speed[0] = RdF(actor + kScrewValue); s.speed[1] = g.screws[actor].rate; }
        if ((flags & kEntPlatform) != 0) {
            // A platform moves by itself in every game, alike: told when its state changes, when it sets off,
            // stops or turns round, and else now and then, for the others to see theirs has not gone astray.
            Game::PlatSent& was = g.platSent[key];
            const auto way = [](float d) { return d > 0.05f ? 1 : d < -0.05f ? -1 : 0; };
            const int turned = static_cast<int16_t>(static_cast<uint16_t>(tilt - was.angle));
            const int dx = was.seen ? way((screw ? s.speed[0] : s.pos[0]) - was.x) : 0, dy = was.seen ? way(s.pos[1] - was.y) : 0;
            const int da = turned > 8 ? 1 : turned < -8 ? -1 : 0;
            const bool changed = !was.seen || dx != was.dirX || dy != was.dirY || da != was.dirA || g.lastSentState[key] != state;
            was = {screw ? s.speed[0] : s.pos[0], s.pos[1], dx, dy, static_cast<uint16_t>(tilt), da, true};
            const uint32_t since = g.seq - g.lastSentFrame[key];
            const bool moving = dx != 0 || dy != 0 || da != 0;
            // On nobody's screen nor near it, nor stood on: once a second will do.
            const bool seen = screw || PlatformSeen(s.pos[0], s.pos[1]) || g.ourStep == key;
            const uint32_t every = !seen ? 60u : !moving ? 30u : screw || PlatformSteered(actor) ? 3u : kPlatformCheck;
            ++g.platFrames;
            // (One that trembles would tell of every turn: not sooner than some frames after the last.)
            if (since < every && !(changed && ((seen && since >= 5) || g.lastSentState[key] != state))) return;
            g.lastSentState[key] = state;
            g.lastSentFrame[key] = g.seq;
            ++g.platReports;
            out.push_back(s);
            return;
        }
        if (IsYoshiKey(key)) {   // a Yoshi: every frame
            g.lastSentFrame[key] = g.seq;
            ++g.entFrames;
            ++g.entReports;
            out.push_back(s);
            return;
        }
        // (A flying ? block, 223, flies along: its place is told like an enemy's. Each game had it where its own copy had
        // got to since it was made there: 75 px apart, 4-5.)
        if (!TellEntity(s, !IsItemKey(key) && IsBlock(actor) && Profile(actor) != 223, IsBoss(actor))) return;
        out.push_back(s);
    };
    for (const auto& [flag, actor] : g.flagToActor) {
        if (!InRam(actor) || Memory::Read32(actor + kActSpawnFlag) != flag || (Memory::Read8(flag) & 1) == 0) continue;
        const bool platform = IsPlatform(actor);
        if ((Memory::Read8(actor + kActKind) != kKindEnemy && !platform && !IsThrowable(actor) && !IsItemBubble(actor) && !IsThrownShot(Profile(actor))) || Profile(actor) == kProfileGoalPole) continue;
        if (platform || WalksByAge(actor)) PlatformAge(actor);   // its age counted from when it is first here
        if (platform && g.traceProfile == 6 && g.seq % 30 == 0) {   // testing: each platform here, as it is
            const uint64_t k = g.flagToKey[flag];
            auto own = g.entityOwner.find(k);
            OLOG("plat %lld %012llX p%u at %.1f,%.1f sp %.2f,%.2f ang %04X %04X %04X age %u state %s owner %d\n",
                 static_cast<long long>(WallMs()), static_cast<unsigned long long>(k), Profile(actor), RdF(actor + kActPos), RdF(actor + kActPos + 4),
                 RdF(actor + kActSpeed), RdF(actor + kActSpeed + 4), Memory::Read16(actor + kActAngle),
                 Memory::Read16(actor + kActAngle + 2), Memory::Read16(actor + kActAngle + 4), PlatformAge(actor),
                 StateName(EnemyState(actor)).c_str(), own == g.entityOwner.end() ? -1 : own->second + 1);
        }
        if (EachGamesOwn(actor) || Profile(actor) == kProfileCloud) continue;
        if (g.centreKick != 0 && g.courseFrames == g.centreKick && IsCentre(actor)) {   // testing: ours put well out
            const uint32_t at = actor + (Profile(actor) == kProfileCentre ? 916u : static_cast<uint32_t>(kActAngle) + 4u);
            Memory::Write16(at, static_cast<uint16_t>(Memory::Read16(at) + 0x3000));
            OLOG("online: test: centre %012llX kicked\n", static_cast<unsigned long long>(g.flagToKey[flag]));
        }
        if (platform && g.courseFrames > 90) {   // for the log: one on our screen that is somewhere else from one frame to the next
            static std::unordered_map<uint32_t, std::array<float, 3>> was;
            static int logs = 0;
            const uint32_t id = Memory::Read32(actor);
            const float x = RdF(actor + kActPos), y = RdF(actor + kActPos + 4);
            if (was.size() > 2000) was.clear();
            auto [w, first] = was.try_emplace(id, std::array<float, 3>{x, y, static_cast<float>(g.courseFrames)});
            if (!first && static_cast<float>(g.courseFrames) - w->second[2] <= 1.5f && std::hypot(x - w->second[0], y - w->second[1]) > 16.0f &&
                NearScreen(x, y, 64.0f) && logs++ < 80) {
                OLOG("online: JUMP: platform %012llX (profile %u) went from %.0f,%.0f to %.0f,%.0f\n",
                     static_cast<unsigned long long>(g.flagToKey[flag]), Profile(actor), w->second[0], w->second[1], x, y);
            }
            w->second = {x, y, static_cast<float>(g.courseFrames)};
        }
        if (platform && MovedByParent(actor)) continue;
        const uint64_t key = g.flagToKey[flag];
        if (platform && IsScrew(actor)) {
            Game::Screw& w = g.screws[actor];
            const float value = RdF(actor + kScrewValue);
            w.rate = w.seen && !w.followed ? std::clamp(value - w.value, -1.0f, 1.0f) : 0.0f;
            w.seen = true;
            w.value = value;
        }
        if (IsBoss(actor)) g.bossKeys.insert(key);
        if (g.killed.count(key) != 0) continue;   // dying: its own fall, everywhere
        if (CoinAtHome(key, actor)) { ++g.coinsLeft; continue; }
        if (OwnEnemy(key, actor, view)) {
            if (platform && IsScrew(actor)) g.screws[actor].followed = false;
            const uint32_t state = EnemyState(actor);
            // (What an enemy threw: where it is, never its state. A fireball put back from Kill to Move closed the game.)
            // (On our Yoshi's tongue or in its mouth: told too, the copies go there by FollowEaten.)
            const bool shared = state != 0 && !IsThrownShot(Profile(actor)) && (platform ? PlatformStateShared(state) : StateShared(state) || EnEatState(state));
            const uint8_t held = !platform && HeldByUs(actor) ? kEntHeld : 0;
            {
                auto found = g.heldSent.find(key);
                const bool was = found != g.heldSent.end() && found->second;
                if ((held != 0) != was && g.heldLogs++ < 40) {
                    OLOG("online: enemy %012llX (profile %u%s) %s our player's hands\n", static_cast<unsigned long long>(key),
                         Profile(actor), IceState(EnemyState(actor)) ? ", frozen" : "", held ? "in" : "out of");
                }
                if (held != 0 || found != g.heldSent.end()) g.heldSent[key] = held != 0;   // (only ones carried at some time)
                if (held && g.seq % 60 == 0 && g.heldLogs++ < 40) {   // (testing: the pose sent with it)
                    const uint32_t mdl = Memory::Read32(g.localPlayer + kPyMdl);
                    OLOG("online: holding: anim %d, upper body %d\n", InRam(mdl) ? static_cast<int>(Memory::Read32(mdl + kMdlAnm)) : -1,
                         InRam(mdl) ? static_cast<int>(Memory::Read32(mdl + kMdlBodyAnm)) : -1);
                }
            }
            offer(key, actor, shared ? state : 0, static_cast<uint8_t>((platform ? kEntPlatform : 0) | held));
            if (g_debug && ((key >> 32) & 0xFFFF) == 20 && g.seq % 30 == 0) {
                ODBG("online: entity %012llX ours: %.1f,%.1f (t=%lld)\n", static_cast<unsigned long long>(key),
                     RdF(actor + kActPos), RdF(actor + kActPos + 4), static_cast<long long>(WallMs()));
            }
        }
    }
    for (const auto& [key, item] : g.netItems) {
        if (item.owner == view.localSlot && InRam(item.actor)) offer(key, item.actor, 0, 0);
    }
    // Yoshis: the one riding it runs it, or else the nearest player (unless another game runs it).
    // Two may start at once (just hatched: the game whose egg it was, and the nearest player's): the one it is
    // ridden in, else the lower slot goes on, the other stops. (Both stopped on hearing of the other, both started
    // again once it was quiet, and so on: it came out of its egg over and over.)
    const auto runningYoshi = [&](uint64_t key) {
        auto at = g.yoshiRunAt.find(key);
        return at != g.yoshiRunAt.end() && g.seq - at->second <= 2;
    };
    std::unordered_set<uint64_t> runElsewhere;
    OnlineClient::ForEachRemoteEntity(300.0, [&](const OnlineClient::RemoteEntity& r) {
        if (!IsYoshiKey(r.state.key) || r.course != g.course || r.area != g.area) return;
        if (runningYoshi(r.state.key) && (r.state.flags & kEntRidden) == 0 && view.localSlot < r.slot) return;
        runElsewhere.insert(r.state.key);
    });
    const uint32_t ridden = InRam(g.localPlayer) ? RideYoshi(g.localPlayer) : 0;
    for (const auto& [key, actor] : g.yoshis) {
        if (!InRam(actor)) continue;
        // (Also the game that made it while no game runs it: the nearest player's game may not have it yet,
        // and would never get it.)
        const bool ours = actor == ridden ||
                          (runElsewhere.count(key) == 0 &&
                           (EntityOwner(key, RdF(actor + kActPos), RdF(actor + kActPos + 4), view) == view.localSlot ||
                            static_cast<int>((key >> 32) & 0xFF) == view.localSlot));
        if (ours) {
            g.yoshiRunAt[key] = g.seq;
            const uint32_t mdl = Memory::Read32(actor + kYoshiMdl);
            const bool full = YoshiMouthFull(actor);
            const bool tongue = Memory::Read32(actor + kYoshiEatStateNow) == kYoshiStateEat;
            offer(key, actor, g.yoshiSettings[key],
                  (actor == ridden ? kEntRidden : 0) | (full ? kEntMouthFull : 0) | (tongue ? kEntTongue : 0));
        }
    }
    if (g.seq % 3 == 0 || out.size() > 0) {
        if (!out.empty()) {
            OnlineClient::SubmitEntities(g.course, g.area, out);
            g.sentEntities += static_cast<uint32_t>(out.size());
        }
    }

    // Follow what the others simulate: glide to where theirs is now (sent a little while ago, so a
    // little further along its way), snap if far off.
    std::vector<OnlineClient::RemoteEntity> in;
    const double now = OnlineClient::NowMs();
    OnlineClient::ForEachRemoteEntity(2200.0, [&](const OnlineClient::RemoteEntity& r) {   // (platforms: told seldom)
        if (r.course != g.course || r.area != g.area) return;
        // (What nobody sees is told of once a second, the rest at least twice; a Yoshi every frame.)
        if (IsYoshiKey(r.state.key)) {
            if (now - r.arrivedMs > 400.0) return;
        } else if ((r.state.flags & kEntPlatform) == 0 && now - r.arrivedMs > 1300.0) return;
        in.push_back(r);
    });
    RunPlatformsForward();
    if (g.platFrames != 0 && g.seq - g.platStatsAt > 1800) {
        OLOG("online: platforms we run: told %u times in %u platform frames\n", g.platReports, g.platFrames);
        g.platStatsAt = g.seq;
        g.platReports = g.platFrames = 0;
    }
    if (g.seq - g.entStatsAt > 1800) {
        if (g.entFrames != 0 || g.coinsLeft != 0) {
            OLOG("online: enemies, items and Yoshis we run: told %u times in %u of their frames (and %u of coins, not told)\n",
                 g.entReports, g.entFrames, g.coinsLeft);
        }
        g.entStatsAt = g.seq;
        g.entReports = g.entFrames = g.coinsLeft = 0;
    }
    for (const OnlineClient::RemoteEntity& r : in) {
        uint32_t actor = 0;
        if (IsYoshiKey(r.state.key)) {
            // (Ours to run: the last of what another said of it is not followed.)
            if (runningYoshi(r.state.key) && (r.state.flags & kEntRidden) == 0) continue;
            FollowYoshi(r);
            continue;
        }
        if (IsItemKey(r.state.key)) {
            auto it = g.netItems.find(r.state.key);
            if (it == g.netItems.end() && MakeLateItem(r)) it = g.netItems.find(r.state.key);
            if (it == g.netItems.end() || it->second.owner == view.localSlot) continue;
            actor = it->second.actor;
            if (g.touchActors.count(actor) != 0) continue;   // given to us: on its way to our player
        } else {
            if (g.killed.count(r.state.key) != 0) continue;
            // Which game runs it (OwnEnemy): a report of an older generation, or of the same one from a
            // higher slot than its runner, is not followed; a newer one (or a lower slot) takes it over.
            {
                const int me = view.localSlot;
                auto own = g.entityOwner.find(r.state.key);
                const int owner = own == g.entityOwner.end() ? -1 : own->second;
                uint16_t& gen = g.entityGen[r.state.key];
                const int16_t ahead = static_cast<int16_t>(r.state.gen - gen);
                if (ahead < 0) continue;   // from before a takeover
                if (ahead == 0 && owner >= 0 && owner != r.slot && r.slot > owner) continue;   // its runner wins
                if (owner == me && g.ownerLogs++ < 200) {
                    OLOG("online: enemy %012llX: player %d runs it now (gen %u)\n",
                         static_cast<unsigned long long>(r.state.key), r.slot + 1, r.state.gen);
                }
                g.entityOwner[r.state.key] = r.slot;
                if (ahead > 0) { g.genChangedAt[r.state.key] = g.seq; g.nearerSince.erase(r.state.key); }
                gen = r.state.gen;
                g.lastRemoteState[r.state.key] = r.state.state;
                g.lastReportSeq[r.state.key] = g.seq;
            }
            if (IsDropKey(r.state.key) && DropKindOfKey(r.state.key) == 0) {   // (a new one: its player's spawner is at work)
                const int by = DropSlot(r.state.key);
                const uint32_t number = static_cast<uint32_t>(r.state.key);
                if (static_cast<int32_t>(number - g.dropLast[by]) > 0 || g.dropLast[by] == 0) {
                    g.dropLast[by] = number;
                    g.dropSeen[by] = g.seq;
                }
            }
            auto f = g.keyToFlag.find(r.state.key);
            auto a = f == g.keyToFlag.end() ? g.flagToActor.end() : g.flagToActor.find(f->second);
            if (a == g.flagToActor.end()) {
                // Not here at all, though it is about to be seen here: made (not from a report sent before it went).
                auto went = g.wentAt.find(r.state.key);
                if (g.traceProfile >= 4 && IsDropKey(r.state.key) && DropKindOfKey(r.state.key) >= 3 && g.seq % 20 == 0) {
                    OLOG("online: test: report of %012llX at %.0f,%.0f, not here: flags %02X, near %d, went %.0f ms before it came\n",
                         static_cast<unsigned long long>(r.state.key), r.state.pos[0], r.state.pos[1], r.state.flags,
                         NearScreen(r.state.pos[0], r.state.pos[1], 64.0f), went == g.wentAt.end() ? -1.0 : r.arrivedMs - went->second);
                }
                if ((r.state.flags & (kEntPlatform | kEntHeld)) == 0 && g.courseFrames > 60 && !g.tearingDown &&
                    NearScreen(r.state.pos[0], r.state.pos[1], 64.0f) &&
                    (went == g.wentAt.end() || r.arrivedMs > went->second + 400.0)) {
                    g.wanted[r.state.key] = {r.state.pos[0], r.state.pos[1], r.slot};
                }
                continue;
            }
            actor = a->second;
            if (!InRam(actor) || Memory::Read32(actor + kActSpawnFlag) != f->second) continue;
            if (Profile(actor) == kProfileGoalPole) continue;   // (an older build's report) each game's own
            if (EachGamesOwn(actor) || Profile(actor) == kProfileCloud) continue;
            // (Its intro first. Not a Sledge Bro's hammer, daMegaHammer_c, which is on the list of bosses by its name: waiting
            // in his hand it counted as in its intro, and no report of it was taken while it stayed so.)
            if (IsBoss(actor) && !BossSettled(actor) && !(Memory::Read8(actor + kActKind) != kKindEnemy && IsThrownShot(Profile(actor)))) continue;
            // (Coming in by car: his end stops the scroll, and our screen is not where theirs is yet.)
            if (g.join.car && g.join.following && Memory::Read32(actor + 0x60) == kCaptainBowserVt) {
                if (BowserEnd(actor, r.state.state) >= 1 && !g.join.inFinal) {
                    g.join.inFinal = true;
                    // The clock has stopped there, with his last hit.
                    const uint32_t clock = Memory::Read32(kStageTimerPtr);
                    const OnlineClient::PeerView& peer = view.peers[r.slot];
                    if (InRam(clock) && peer.samples > 0 && peer.recent[0].state.timer != 0) {
                        Memory::Write32(clock + 4, peer.recent[0].state.timer);
                        Memory::Write8(clock + 12, 1);
                    }
                    OLOG("online: Captain Bowser is on his way out (%s): we see him go\n", StateName(r.state.state).c_str());
                }
                continue;
            }
            if (Profile(actor) == kProfileCliffDonut) {
                // It falls and comes back by itself, taking its surface away and putting it back on the way: only set
                // off from here, never put into a state in between (it came back with nothing to stand on).
                uint32_t& applied = g.lastAppliedState[r.state.key];
                if (r.state.state == kCliffDonutFalls && applied != r.state.state && EnemyState(actor) == kCliffDonutWaits) {
                    PushState(actor, r.state.state);
                }
                if (r.state.state != 0) applied = r.state.state;
                continue;
            }
            if (IsDoor(actor) && DoorInOurUse(actor)) {
                if (r.state.state != 0 && r.state.state != EnemyState(actor) && g.seq % 30 == 0 && g.doorLogs++ < 60) {
                    OLOG("online: door %012llX in our player's use: not %s as in player %d's game\n",
                         static_cast<unsigned long long>(r.state.key), StateName(r.state.state).c_str(), r.slot + 1);
                }
                continue;
            }
        }
        if (!InRam(actor)) continue;
        if (!IsItemKey(r.state.key) && Memory::Read8(actor + kActKind) != kKindEnemy && IsThrownShot(Profile(actor))) {
            // What an enemy threw (a hammer, a fireball: small things, none an enemy): only brought to where its runner
            // has it. Nothing of an enemy's is read or written in it. (A hammer is 1116 bytes: what is kept past that
            // for an enemy went into whatever lay behind it, and the game closed.)
            const float ahead = static_cast<float>(std::clamp((now - r.arrivedMs) / kFrameMs, 0.0, OnlineProto::kEntAhead));
            const float tx = r.state.pos[0] + r.state.speed[0] * ahead, ty = r.state.pos[1] + r.state.speed[1] * ahead;
            const float x = RdF(actor + kActPos), y = RdF(actor + kActPos + 4);
            const bool wide = std::fabs(tx - x) > 64.0f || std::fabs(ty - y) > 64.0f;
            Memory::WriteFloat32(actor + kActPos, wide ? tx : x + (tx - x) * 0.25f);
            Memory::WriteFloat32(actor + kActPos + 4, wide ? ty : y + (ty - y) * 0.25f);
            // A Sledge Bro's hammer (MEGA_HAMMER) is made in his hand and waits there for him to let go. Made here from its
            // runner's word (our Sledge Bro did not throw), or held by ours when he was put into what his runner does next,
            // nobody lets go of it: it hung in the air where it was made for as long as its runner's flew, in up to three
            // of four games (4-7). Still in hand here while its runner's is well away: let go (its flying state).
            constexpr uint32_t kMegaHammerHeld = 0x8099C950u, kMegaHammerFlies = 0x8099C990u;
            if (Profile(actor) == 117) {
                static std::unordered_map<uint64_t, uint32_t> held;
                if (held.size() > 200) held.clear();
                uint32_t& away = held[r.state.key];
                const bool apart = std::fabs(r.state.pos[0] - x) > 64.0f || std::fabs(r.state.pos[1] - y) > 64.0f;
                away = apart && EnemyState(actor) == kMegaHammerHeld ? away + 1 : 0;
                if (away > 2) {   // (reports of it, not frames)
                    away = 0;
                    PushState(actor, kMegaHammerFlies);
                    if (g.traceProfile >= 4 || g.thrownLogs++ < 40) {
                        OLOG("online: MEGA_HAMMER %012llX still in hand here, player %d's at %.0f,%.0f: let go\n",
                             static_cast<unsigned long long>(r.state.key), r.slot + 1, tx, ty);
                    }
                }
            }
            ++g.appliedEntities;
            continue;
        }
        if (!IsItemKey(r.state.key) && (r.state.flags & kEntPlatform) != 0) {
            FollowPlatform(r, actor, now);
            if (IsScrew(actor)) g.screws[actor].value = RdF(actor + kScrewValue);
            ++g.appliedEntities;
            continue;
        }
        if (!IsItemKey(r.state.key) && FindsItsParent(EnemyState(actor))) continue;
        const bool spikeTop = !IsItemKey(r.state.key) && WalksByAge(actor);
        if (spikeTop && (r.state.flags & kEntHeld) == 0 && !IceState(EnemyState(actor))) {
            if (IceState(r.state.state)) {   // frozen there: where it is there, then as any other
                if (Memory::Read8(actor + kEnDead) != 0) continue;
            } else {
                g.lastAppliedState[r.state.key] = r.state.state;
                FollowSpikeTop(r, actor, now);
                ++g.appliedEntities;
                continue;
            }
        }
        const bool block = !IsItemKey(r.state.key) && IsBlock(actor);
        // Between reports it goes on as it went (TellEntity: the game running it reckons the same, and says when
        // that is no longer right).
        float ahead = static_cast<float>(std::clamp((now - r.arrivedMs) / kFrameMs, 0.0, OnlineProto::kEntAhead));
        float tx = r.state.pos[0], ty = r.state.pos[1];
        if ((r.state.flags & OnlineProto::kEntGoX) != 0) tx += r.state.speed[0] * ahead;
        if ((r.state.flags & OnlineProto::kEntGoY) != 0) ty += r.state.speed[1] * ahead;
        const bool inHands = !IsItemKey(r.state.key) && (r.state.flags & kEntHeld) != 0;   // (its speed: a place on its player)
        // Held by that player there: on its stand-in, as far from it as there (both shown as late). The
        // place is kept again each frame the stand-in is posed (PlaceHeldBy).
        bool held = false;
        if (!IsItemKey(r.state.key) && (r.state.flags & kEntHeld) != 0 && r.slot < kMaxPlayers) {
            const int puppet = PuppetOfSlot(r.slot);
            if (puppet >= 1 && puppet < kMaxPlayers && g.puppets[puppet].shown && InRam(g.puppets[puppet].actor)) {
                const uint32_t pa = g.puppets[puppet].actor;
                // (frozen: the offset is its ice block's; the enemy goes as far as its block does)
                const uint32_t part = HeldPart(actor);
                tx = RdF(pa + kActPos) + r.state.speed[0] - (RdF(part + kActPos) - RdF(actor + kActPos));
                ty = RdF(pa + kActPos + 4) + r.state.speed[1] - (RdF(part + kActPos + 4) - RdF(actor + kActPos + 4));
                Game::HeldThing& h = g.heldBy[r.slot];
                if (h.actor != actor && g.heldLogs++ < 30) {
                    OLOG("online: enemy %012llX (profile %u%s) held by player %d: in its stand-in's hands here\n",
                         static_cast<unsigned long long>(r.state.key), Profile(actor), IceState(EnemyState(actor)) ? ", frozen" : "",
                         r.slot + 1);
                }
                if (h.actor != actor) h.since = g.seq;
                h.actor = actor;
                h.profile = static_cast<uint16_t>(Profile(actor));
                h.dx = r.state.speed[0];
                h.dy = r.state.speed[1];
                h.seenAt = g.seq;
                held = true;
                ahead = 0;
            }
        }
        float x = RdF(actor + kActPos), y = RdF(actor + kActPos + 4);
        const bool bySelf = !IsItemKey(r.state.key) && Memory::Read32(actor + 0x60) == kCaptainBowserVt && Memory::Read8(actor + 5870) == 0;   // (SwayBowser)
        if (bySelf) {
        } else if (held || std::fabs(tx - x) > 96.0f || std::fabs(ty - y) > 96.0f) {
            if (!held && !block && !IsItemKey(r.state.key) && NearScreen(tx, ty, -16.0f) && !NearScreen(x, y, 0.0f) &&
                g.popLogs++ < 60) {
                OLOG("online: enemy %012llX (profile %u) jumps into sight: %.0f,%.0f to %.0f,%.0f, where player %d has it\n",
                     static_cast<unsigned long long>(r.state.key), Profile(actor), x, y, tx, ty, r.slot + 1);
            }
            x = tx;
            y = ty;
        } else {
            x += (tx - x) * 0.35f;
            y += (ty - y) * 0.35f;
        }
        if (g.traceProfile == 1) {   // testing: which actors the others move here, and how far
            const float dx = x - RdF(actor + kActPos), dy = y - RdF(actor + kActPos + 4);
            if ((std::fabs(dx) > 0.5f || std::fabs(dy) > 0.5f) && g.seq % 10 == 0) {
                OLOG("online: follow %012llX profile %u moved %.1f,%.1f to %.1f,%.1f\n",
                     static_cast<unsigned long long>(r.state.key), Profile(actor), dx, dy, x, y);
            }
        }
        if (!IsItemKey(r.state.key) && IceState(EnemyState(actor))) {
            // Frozen here: its ice block is what moves (carried, thrown; the enemy is held in it), so the
            // block goes where its runner's is.
            const float dx = x - RdF(actor + kActPos), dy = y - RdF(actor + kActPos + 4);
            ForEachIce(actor, [&](uint32_t ice) {
                Memory::WriteFloat32(ice + kActPos, RdF(ice + kActPos) + dx);
                Memory::WriteFloat32(ice + kActPos + 4, RdF(ice + kActPos + 4) + dy);
                if (held) {   // (not falling by itself here: it is in someone's hands)
                    Memory::WriteFloat32(ice + kActSpeed, 0.0f);
                    Memory::WriteFloat32(ice + kActSpeed + 4, 0.0f);
                }
            });
        }
        if (block && !IsItemKey(r.state.key) && Profile(actor) == 223 && (r.state.pos[0] != 0.0f || r.state.pos[1] != 0.0f)) {
            // A flying ? block: it flies on by itself here at the same speed, so it is put where its runner's is once
            // for each report, and left to fly between them. (Eased to the report each frame it lagged and jumped.)
            static std::unordered_map<uint64_t, double> put;
            if (put.size() > 200) put.clear();
            double& at = put[r.state.key];
            if (at != r.arrivedMs) {
                at = r.arrivedMs;
                const float mine = RdF(actor + kActPos);
                if (std::fabs(r.state.pos[0] - mine) > 3.0f) {
                    // (Its place, the one before, and what it keeps of it further in: it goes on from those.)
                    const float by = r.state.pos[0] - mine;
                    Memory::WriteFloat32(actor + kActPos, r.state.pos[0]);
                    Memory::WriteFloat32(actor + kActPos + 12, RdF(actor + kActPos + 12) + by);
                    for (uint32_t o = 2024; o <= 2184; o += 4) {
                        const float v = RdF(actor + o);
                        if (std::fabs(v - mine) < 20.0f) Memory::WriteFloat32(actor + o, v + by);
                    }
                }
            }
        }
        if (!block && !bySelf) {
            if (IsDropKey(r.state.key) && DropKindOfKey(r.state.key) == 0 && StateName(EnemyState(actor)).find("::StateID_Fall") != std::string::npos) {
                // (On its parachute it is put to a side of this each frame.)
                Memory::WriteFloat32(actor + kParaBomSwayX, RdF(actor + kParaBomSwayX) + x - RdF(actor + kActPos));
            }
            Memory::WriteFloat32(actor + kActPos, x);
            Memory::WriteFloat32(actor + kActPos + 4, y);
            if (!spikeTop) Memory::WriteFloat32(actor + kActSpeed, inHands ? 0.0f : r.state.speed[0]);
            if (!spikeTop) Memory::WriteFloat32(actor + kActSpeed + 4, inHands ? 0.0f : r.state.speed[1]);
            if (!spikeTop) Memory::Write8(actor + kActDirection, r.state.direction);
        }
        if (!IsItemKey(r.state.key)) {
            if (!block && !spikeTop) {   // facing (turns: told in steps, smoothed here)
                const int16_t mine = static_cast<int16_t>(Memory::Read16(actor + kActAngle + 2));
                const int turn = static_cast<int16_t>(r.state.angleY - mine);
                Memory::Write16(actor + kActAngle + 2, static_cast<uint16_t>(mine + (std::abs(turn) < 0x100 ? turn : turn * 2 / 5)));
            }
            // Its state, when that game's copy changed to one (kicked: sliding; stomped: in its shell...).
            uint32_t& applied = g.lastAppliedState[r.state.key];
            // Its state, when its runner's copy changed to one, or when ours has been in another for a
            // while (it went its own way here: a wall, a ledge, a hit that never reached its runner).
            uint32_t& mismatch = g.stateMismatch[r.state.key];
            const uint32_t mine = EnemyState(actor);
            mismatch = (r.state.state != 0 && mine != 0 && mine != r.state.state && !block) ? mismatch + 1 : 0;
            if (!block) FollowEaten(actor, r.state.key, r.slot, r.state.state);
            if (IsBridgeSwitch(actor)) {
                if (r.state.state != 0 && r.state.state != kBigSwitchWait) PressBridgeSwitch(actor, r.slot);
            } else if (r.state.state != 0 && (r.state.state != applied || mismatch > 20)) {
                const bool again = r.state.state == applied;
                applied = r.state.state;
                mismatch = 0;
                const uint32_t now = EnemyState(actor);
                // (Frozen here: it thaws by itself, as it does there; never pulled out of its ice.)
                const bool thaw = IceState(now) && !IceState(r.state.state);
                const bool sharedState = StateShared(r.state.state) && (!spikeTop || IceState(r.state.state));
                // (A hidden block is shown by its hit, not by its state alone: ShowUsed.)
                const bool hidden = block && IsObjBlock(actor) && Memory::Read32(actor + kObjBlockKind) == kObjBlockHidden;
                // (Told late by a slower game: ours is over, and does not play again.)
                const bool back = IsBoss(actor) && (StateName(r.state.state).find("::StateID_Intro") != std::string::npos ||
                                                    BowserEnd(actor, now) > BowserEnd(actor, r.state.state) ||
                                                    // (His final attack ends by itself: cut short, its flame stayed for good. Come
                                                    // into in the middle, it is left out: he waits, then goes as he does there.)
                                                    (BowserEnd(actor, now) == 1 && BowserEnd(actor, r.state.state) >= 2) ||
                                                    (g.join.inFinal && BowserEnd(actor, r.state.state) == 1));
                if (now != 0 && now != r.state.state && sharedState && !thaw && !hidden && !back &&
                    ReadyForState(actor, now, r.state.state, again)) {
                    if (IceState(r.state.state) && g.freezeLogs++ < 30) {
                        OLOG("online: enemy %012llX (profile %u) frozen in player %d's game: here too\n",
                             static_cast<unsigned long long>(r.state.key), Profile(actor), r.slot + 1);
                    }
                    GuestCall change;
                    // (dActorMultiState_c::changeState is the manager's own, through its vtable +24: platforms'
                    // dActorState_c has the other kind of manager, called the same way)
                    change.c->gpr[3] = actor + kActStateMgr;
                    change.c->gpr[4] = r.state.state;
                    g.applyingRemote = true;
                    change.Run(Memory::Read32(Memory::Read32(actor + kActStateMgr) + 24));
                    g.applyingRemote = false;
                    g.remoteDrivenAt[Memory::Read32(actor)] = g.seq;
                    if (const BlockKind* bk = block ? BlockKindOf(actor) : nullptr; bk != nullptr && r.state.state == bk->hitWait) LookUsed(actor);
                    if (g.stateLogs++ < 300) {
                        OLOG("online: enemy %012llX (profile %u) %s -> %s, as in player %d's game\n",
                             static_cast<unsigned long long>(r.state.key), Profile(actor), StateName(now).c_str(),
                             StateName(r.state.state).c_str(), r.slot + 1);
                    }
                }
            }
        }
        ++g.appliedEntities;
        if (g_debug && ((r.state.key >> 32) & 0xFFFF) == 20 && g.seq % 30 == 0) {
            ODBG("online: entity %012llX follows P%d: %.1f,%.1f (t=%lld)\n", static_cast<unsigned long long>(r.state.key),
                 r.slot + 1, x, y, static_cast<long long>(WallMs()));
        }
    }
}

void StartCourse(uint16_t course) {
    // As the world map does when a course is entered: dInfo_c::startGame with the course.
    const uint32_t info = Memory::Read32(kInfoInstance);
    if (!InRam(info)) return;
    GuestCall call;
    const uint32_t sgi = call.Scratch(0);
    for (uint32_t i = 0; i < 16; i += 4) Memory::Write32(sgi + i, Memory::Read32(kStartGameInfo + i));
    // As Newer's world map fills it (StartLevelInfo): no replay, no hint movie, the course's start.
    Memory::Write32(sgi + 0, 0);
    Memory::Write8(sgi + 4, 0xFF);
    Memory::Write8(sgi + 5, static_cast<uint8_t>(g.startEntrance));   // entrance: the course's start (testing: another)
    Memory::Write8(sgi + 6, static_cast<uint8_t>(g.startArea));       // area 1 (testing: another)
    Memory::Write8(sgi + 7, 0);
    Memory::Write32(sgi + 8, 0);
    Memory::Write8(sgi + 0xC, static_cast<uint8_t>(course >> 8));
    Memory::Write8(sgi + 0xD, static_cast<uint8_t>(course));
    Memory::Write8(sgi + 0xE, static_cast<uint8_t>(course >> 8));
    Memory::Write8(sgi + 0xF, static_cast<uint8_t>(course));
    call.c->gpr[3] = info;
    call.c->gpr[4] = sgi;
    call.Run(kFnStartGame);
    OLOG("online: starting course %d-%d\n", (course >> 8) + 1, (course & 0xFF) + 1);
}

void ApplyPlayerHit(const Event& e);

// Another player's fireball: made here too, as theirs (their puppet's player number in its settings),
// so it flies their way. It hits things here as it does there.
// Another player's block hit (a ? block or brick of the background): played here as in their game, so
// the block bounces (or breaks) here too and stays solid while it does. Whatever comes out of it is
// that player's game's (sent from there): the copies made here go.
void SendWorldSounds();
void ApplyDonut(const Event& e);
void ApplyItemAsk(const Event& e);
void ItemsAhead();
void ApplyHipQuake(const Event& e);
void ApplyWorldSounds(const Event& e);
// P switches: dPSwManager_c (+4 the kinds on, +8 their time left), which runs the switch's time, its
// music and its end. A press here (a kind coming on, or its time put back up) goes to the room; theirs
// come on here (the blocks and coins it swaps are event flags, synced as such).
constexpr uint32_t kPSwInstance = 0x8042A000u;
constexpr uint32_t kSndSceneMgr = 0x8042A4A8u;
constexpr uint32_t kFnPSwMusic = 0x8019BC50u;   // SndSceneMgr: 8, the P switch's music
void SyncPSwitch() {
    const uint32_t mgr = Memory::Read32(kPSwInstance);
    if (!InMem(mgr)) return;
    const uint32_t bits = Memory::Read32(mgr + 4);
    for (uint32_t k = 0; k < 4; ++k) {
        const bool on = (bits >> k) & 1, was = (g.pswBits >> k) & 1;
        const uint32_t time = on ? Memory::Read32(mgr + 8 + 4 * k) : 0;
        if (on && (!was || time > g.pswTime[k] + 2) && g.courseFrames > 30 && time > 0) {
            Event e;
            e.type = kEvShot;   // live only
            e.course = g.course;
            e.a = static_cast<uint32_t>(g.area) << 24;
            e.b = kPSwitchTag | k;
            e.c = time;
            OnlineClient::SendEvent(e);
            OLOG("online: P switch %u on here (%u frames)\n", k, time);
        }
        g.pswTime[k] = time;
    }
    g.pswBits = bits;
}
void ApplyPSwitch(const Event& e) {
    if (!g.active || !g.inCourse || e.course != g.course || (e.a >> 24) != g.area) return;
    const uint32_t mgr = Memory::Read32(kPSwInstance), k = e.b & 0xFF;
    if (!InMem(mgr) || k >= 4 || e.c == 0 || e.c > 100000) return;
    const uint32_t bits = Memory::Read32(mgr + 4);
    const bool was = (bits >> k) & 1;
    if (was && Memory::Read32(mgr + 8 + 4 * k) >= e.c) return;   // on here already, as long
    Memory::Write32(mgr + 4, bits | (1u << k));
    Memory::Write32(mgr + 8 + 4 * k, e.c);
    g.pswBits = bits | (1u << k);   // (theirs: not news to send back)
    g.pswTime[k] = e.c;
    if (!was && InMem(Memory::Read32(kSndSceneMgr))) {
        GuestCall music;
        music.c->gpr[3] = Memory::Read32(kSndSceneMgr);
        music.c->gpr[4] = 8;
        music.Run(kFnPSwMusic);
    }
    OLOG("online: P switch %u on by player %d (%u frames)\n", k, e.slot + 1, e.c);
}
void ApplyBlockHit(const Event& e) {
    if (g.tearingDown || !g.inCourse || e.course != g.course || (e.a >> 24) != g.area) return;
    GuestCall call;
    const uint32_t mgr = Memory::Read32(call.c->gpr[13] - 22632);
    if (!InRam(mgr)) return;
    const uint32_t h = call.Scratch(0);
    Memory::Write32(h, e.c);
    Memory::Write32(h + 4, e.d);
    Memory::Write32(h + 8, e.e);
    Memory::Write8(h + 12, static_cast<uint8_t>(e.a >> 16));
    Memory::Write8(h + 13, static_cast<uint8_t>(e.a));
    Memory::Write8(h + 15, static_cast<uint8_t>(e.a >> 8));
    // Hit by that player: its stand-in here (else player 0's number, as the game itself falls back to).
    int who = 0;
    const int puppet = PuppetOfSlot(e.slot);
    if (puppet >= 1 && puppet < kMaxPlayers && InRam(g.puppets[puppet].actor)) {
        for (int i = 0; i < 4; ++i) if (GetPlayer(i) == g.puppets[puppet].actor) { who = i; break; }
    }
    Memory::Write8(h + 14, static_cast<uint8_t>(who));
    float x, y;
    {
        const int32_t ix = static_cast<int32_t>(e.c), iy = static_cast<int32_t>(e.d);
        x = static_cast<float>(ix);
        y = static_cast<float>(static_cast<uint16_t>(-iy));
    }
    {
        // Nothing there any more: broken here a moment before (both hit it at once). The game takes an empty place
        // for a ? block with a coin: a brick both had broken came back as a used block, for good.
        GuestCall unit;
        unit.c->gpr[3] = Memory::Read32(unit.c->gpr[13] - 22704);
        unit.c->gpr[4] = e.c & 0xFFFF;
        unit.c->gpr[5] = (0u - e.d) & 0xFFFF;
        unit.c->gpr[6] = 0;
        if (InMem(unit.c->gpr[3]) && (unit.Run(kFnGetMaskedUnit) & 0xFFFF) == 0) {
            if (g.echoItemLogs++ < 40) {
                OLOG("online: player %d hit the block at %d,%d: broken here already\n", e.slot + 1,
                     static_cast<int32_t>(e.c), static_cast<int32_t>(e.d));
            }
            return;
        }
    }
    g.replayedHits.push_back({x, y, g.seq});
    if (g.replayedHits.size() > 16) g.replayedHits.erase(g.replayedHits.begin());
    call.c->gpr[3] = mgr;
    call.c->gpr[4] = h;
    g.hitTile = TileKey(e.c, 0u - e.d);
    g.applyingRemote = true;
    g.replayingBlock = true;
    call.Run(0x800883E0u);
    g.replayingBlock = false;
    g.applyingRemote = false;
    if (g.echoItemLogs < 40) {
        ++g.echoItemLogs;
        OLOG("online: player %d hit the block at %d,%d (kind %u): played here (as player %d)\n", e.slot + 1,
             static_cast<int32_t>(e.c), static_cast<int32_t>(e.d), (e.a >> 16) & 0xFF, who);
    }
}

void ApplyShot(const Event& e) {
    if ((e.b & 0xFFFF0000u) == kBowserThrowTag) { ApplyThrow(e); return; }
    if ((e.b & 0xFFFF0000u) == kBowserBrokeTag) { ApplyBroke(e); return; }
    if ((e.b & 0xFFFF0000u) == kMeteorTag) { ApplyMeteor(e); return; }
    if (g.tearingDown) return;
    if (!g.inCourse || e.course != g.course || (e.a >> 24) != g.area || !InRam(g.localPlayer)) return;
    const int puppet = PuppetOfSlot(e.slot);
    if (puppet < 1 || puppet >= kMaxPlayers || !g.puppets[puppet].shown) return;
    GuestCall call;
    const uint32_t pos = call.Scratch(0), ang = call.Scratch(16);
    Memory::Write32(pos, e.d);
    Memory::Write32(pos + 4, e.e);
    Memory::WriteFloat32(pos + 8, RdF(g.localPlayer + kActPos + 8));
    Memory::Write16(ang, 0); Memory::Write16(ang + 2, 0); Memory::Write16(ang + 4, 0);
    const uint16_t profile = static_cast<uint16_t>(e.b & 0xFFFF);
    if (profile == kProfileCarShot) {
        // Their clown car's bullet: out of their car as it is seen here, with the puff and the bang (as the car's own
        // 0x80E31188 goes on after making it). What it hits, their game counts (DamageTick).
        const uint32_t car = CarOf(puppet);
        if (car == 0 || Memory::Read8(car + 292) == 0) return;
        const bool left = (e.c & 1u) != 0;
        Memory::WriteFloat32(pos, RdF(car + kActPos) + (left ? -32.0f : 32.0f));
        Memory::WriteFloat32(pos + 4, RdF(car + kActPos + 4) + 32.0f);
        Memory::WriteFloat32(pos + 8, 0.0f);
        call.c->gpr[3] = profile;
        call.c->gpr[4] = 0;
        call.c->gpr[5] = pos;
        call.c->gpr[6] = 0;
        call.c->gpr[7] = 0;
        g.applyingRemote = true;
        const uint32_t made = call.Run(kFnConstruct);
        g.applyingRemote = false;
        if (InRam(made)) {
            Memory::WriteFloat32(made + kActSpeed, left ? -5.0f : 5.0f);
            Memory::Write16(made + 8, kProfileShownShot);
            g.shownShots.insert(Memory::Read32(made));
        }
        GuestCall puff;
        const uint32_t at = puff.Scratch(0), turn = puff.Scratch(16), scale = puff.Scratch(32);
        for (uint32_t i = 0; i < 3; ++i) {
            Memory::Write32(at + 4 * i, Memory::Read32(pos + 4 * i));
            Memory::WriteFloat32(scale + 4 * i, 0.1f);
        }
        Memory::Write32(turn, 0); Memory::Write32(turn + 4, 0);
        puff.c->gpr[3] = 0x80E59534u;   // "Wm_en_killervanish"
        puff.c->gpr[4] = 0;
        puff.c->gpr[5] = at;
        puff.c->gpr[6] = turn;
        puff.c->gpr[7] = scale;
        puff.Run(0x8016C890u);
        if (const uint32_t mgr = Memory::Read32(0x8042A488u); InRam(mgr)) {
            GuestCall bang;
            const uint32_t h = bang.Scratch(0);
            Memory::Write32(h, 0);
            bang.c->gpr[3] = mgr;
            bang.c->gpr[4] = h;
            bang.c->gpr[5] = 674;
            bang.c->gpr[6] = 1;
            bang.Run(0x80195090u);
            bang.c->gpr[3] = h;
            bang.Run(0x8027A200u);
        }
        ++g.gotShots;
        if (g.shotLogs++ < 30) OLOG("online: player %d's clown car fires here (%08X at %.0f,%.0f)\n", e.slot + 1, made, RdF(pos), RdF(pos + 4));
        return;
    }
    const bool hammer = profile == kProfileHammer;
    if (profile != kProfileFireBall && profile != kProfileIceBall && !hammer) return;
    call.c->gpr[3] = profile;
    call.c->gpr[4] = hammer ? 0u : ((e.c & ~0xFu) | static_cast<uint32_t>(puppet));
    call.c->gpr[5] = pos;
    call.c->gpr[6] = ang;
    call.c->gpr[7] = hammer ? Memory::Read8(g.puppets[puppet].actor + 911) : 0;
    g.applyingRemote = true;
    const uint32_t made = call.Run(kFnConstruct);
    const uint32_t thrower = g.puppets[puppet].actor;
    if (hammer && InRam(made) && InRam(thrower)) {
        // As Newer's throw goes on: the thrower (their stand-in), its scale, then off it goes.
        Memory::Write32(made + 1104, Memory::Read32(thrower));
        Memory::Write32(made + 1112, static_cast<uint32_t>(puppet) + 256);
        const uint32_t scale = Memory::Read32(kHammerScale);
        Memory::Write32(made + 220, scale);
        Memory::Write32(made + 224, scale);
        Memory::Write32(made + 228, scale);
        const uint32_t vt = Memory::Read32(made + 96);
        const uint32_t start = InRam(vt) ? Memory::Read32(vt + 140) : 0;
        if (start >= 0x80000000u && start < 0x81800000u) {
            GuestCall go;
            go.c->gpr[3] = made;
            go.c->gpr[4] = thrower;
            go.Run(start);
        }
    }
    g.applyingRemote = false;
    if (InRam(made)) g.shownShots.insert(Memory::Read32(made));
    ++g.gotShots;
    if (g.shotLogs++ < 30) {
        OLOG("online: player %d's %s here (%08X)\n", e.slot + 1,
             hammer ? "hammer" : profile == kProfileIceBall ? "ice ball" : "fireball", made);
    }
}

// The red ring of this area: gone through here (its state), everyone hears; its time over, the coins start anew.
void RedTick() {
    if (g.redRing == 0) return;
    if (!InRam(g.redRing) || Memory::Read32(g.redRing + kActSpawnFlag) != g.redRingFlag || Profile(g.redRing) != kProfileRedRing) {
        g.redRing = 0;
        if (g.redRingGone) { g.redRingGone = false; g.redStarted = false; g.redTaken.clear(); }
        return;
    }
    const uint32_t st = EnemyState(g.redRing);
    const uint32_t mng = Memory::Read32(kSwitchInstance);
    const uint64_t flags = InRam(mng) ? ReadFlags(mng) : 0;
    if (st == kRedRingKill && !g.redRingGone) {
        g.redRingGone = true;
        g.redGoneAt = std::max(1u, g.seq);
    } else if (st == kRedRingWait) {
        g.redFlagsBefore = flags;
        if (g.redRingGone) {
            g.redRingGone = false;
            g.redStarted = false;
            g.redTaken.clear();
            g.redOffHeld = 0;
        }
    }
    // Gone through, three frames on: the event it set is known (told with it: the others hold on to it, below).
    if (g.redRingGone && g.redGoneAt != 0 && g.seq - g.redGoneAt >= 3) {
        g.redGoneAt = 0;
        const uint64_t set = flags & ~g.redFlagsBefore;
        if (set != 0 && (set & (set - 1)) == 0) {
            int bit = 0;
            while (((set >> bit) & 1) == 0) ++bit;
            g.redEvent = bit;
        }
        auto k = g.flagToKey.find(g.redRingFlag);
        if (k != g.flagToKey.end()) ReportRed(k->second, "gone through");
    }
    // The player who takes the last coin ends the ring in their game, and its event goes out for everyone: the coins
    // hide. Their word of that coin gets here half a second later: this player stayed one coin short, with no reward.
    // So the event going out by another game's word waits here until the coins owed are taken (see Online's kEvFlag).
    if (g.redOffHeld != 0) {
        bool owed = false;
        for (const auto& [actor, left] : g.touchActors) if (InRam(actor) && Profile(actor) == kProfileRedCoin) owed = true;
        const uint32_t held = g.seq - g.redOffHeld;
        if ((held >= 45 && !owed) || held >= 150 || !g.redRingGone) {
            g.redOffHeld = 0;
            if (g.redEvent >= 0 && g.redRingGone) WriteFlag(static_cast<uint32_t>(g.redEvent), false);
            OLOG("online: the red ring's event goes out here too (held %u frames)\n", held);
        }
    }
}

// Red coins (their ring) another player took: held on this player until this game takes them too.
void TouchTaken() {
    RedTick();
    if (g.touchActors.empty() || !InRam(g.localPlayer)) return;
    for (auto it = g.touchActors.begin(); it != g.touchActors.end();) {
        const uint32_t actor = it->first;
        if (!InRam(actor) || it->second == 0) { it = g.touchActors.erase(it); continue; }
        // (Done: the coin taken, the ring gone through.)
        if (const uint16_t pr = Profile(actor); (pr == kProfileRedCoin && EnemyState(actor) == kRedCoinGet) ||
                                                (pr == kProfileRedRing && EnemyState(actor) == kRedRingKill)) {
            it = g.touchActors.erase(it);
            continue;
        }
        --it->second;
        // (A red coin not out yet, or hidden again: left where it is.)
        if (Profile(actor) == kProfileRedCoin && EnemyState(actor) != kRedCoinMove) { ++it; continue; }
        Memory::WriteFloat32(actor + kActPos, RdF(g.localPlayer + kActPos));
        Memory::WriteFloat32(actor + kActPos + 4, RdF(g.localPlayer + kActPos + 4) + 12.0f);
        ++it;
    }
}

// A star coin another player took: gone from this course too (the nearest star coin sprite to where they
// took it, for good: never made again here).
void RemoveStarCoinNear(float x, float y, int slot) {
    uint32_t best = 0, bestFlag = 0;
    float bd = 160.0f;
    for (const auto& [flag, actor] : g.flagToActor) {
        if (!InRam(actor) || Memory::Read32(actor + kActSpawnFlag) != flag) continue;
        auto k = g.flagToKey.find(flag);
        if (k == g.flagToKey.end() || static_cast<uint16_t>(k->second >> 32) != kSpriteStarCoin) continue;
        const float d = std::hypot(RdF(actor + kActPos) - x, RdF(actor + kActPos + 4) - y);
        if (d < bd) { bd = d; best = actor; bestFlag = flag; }
    }
    if (best == 0) {
        OLOG("online: no star coin loaded near %.0f,%.0f: kept out when it would be made\n", x, y);
        return;
    }
    g.killed.insert(g.flagToKey[bestFlag]);
    ForgetSpriteActor(best);
    GuestCall call;
    call.c->gpr[3] = best;
    call.c->gpr[4] = 1;
    g.applyingRemote = true;
    call.Run(kFnDeleteActor);
    g.applyingRemote = false;
    OLOG("online: star coin %08X taken by player %d: gone here too\n", best, slot + 1);
}

// Star coins: one taken here goes to the room; one taken by anyone in this course counts here too
// (kept: the coin is gone for everyone, also after a miss).
void SyncStarCoins() {
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t now = Memory::Read32(kCollectionCoin + 4 * i);
        if (now != kCoinNotTaken && g.lastCoins[i] == kCoinNotTaken && !g.starCoins[i]) {
            g.starCoins[i] = true;
            Event e;
            e.type = kEvStarCoin;
            e.course = g.course;
            e.a = i;
            if (InRam(g.localPlayer)) {   // where it was taken: the others take that coin out of their course
                e.b = Memory::Read32(g.localPlayer + kActPos);
                e.c = Memory::Read32(g.localPlayer + kActPos + 4);
                e.d = 1;
                e.e = g.area + 1u;   // the area it was in (0: an older build, not known)
            }
            OnlineClient::SendEvent(e);
            OLOG("online: we took star coin %u\n", i + 1);
        }
        if (g.starCoins[i] && now == kCoinNotTaken) {
            Memory::Write32(kCollectionCoin + 4 * i, 0);   // as ours
            OLOG("online: star coin %u counts here (taken by another player)\n", i + 1);
        }
        g.lastCoins[i] = Memory::Read32(kCollectionCoin + 4 * i);
    }
}

void OnEvent(const Event& e) {
    switch (e.type) {
    case kEvKill:
        if (e.course == g.course) { ++g.gotKills; ApplyKill(e); }
        break;
    case kEvTile:
        if (e.course == g.course) {
            ++g.gotTiles;
            const uint64_t place = (static_cast<uint64_t>(e.a) << 32) | e.b;
            // Changed by both at once, each to something else: each took the other's, for good. The lower one's is it.
            if (auto own = g.ownTileAt.find(place); own != g.ownTileAt.end() && g.seq - own->second < 60 && g.localSlot >= 0 && g.localSlot < e.slot) {
                const Event ours = g.tiles[place];
                if ((ours.c & kTileByBlockHit) == 0 && (e.c & kTileByBlockHit) == 0 && ours.c != e.c) { OnlineClient::SendEvent(ours); break; }
            }
            g.tiles[place] = e;
            g.tileAt[place] = g.seq;
            if (g.courseFrames > 0) ApplyTile(e);
        }
        break;
    case kEvFlag:
        if (e.course == g.course) {
            g.flags[e.a] = e.b;
            if (g.inCourse && (e.a >> 8) == g.area && e.b == 0 && g.redRingGone && g.redEvent >= 0 && static_cast<int>(e.a & 0xFF) == g.redEvent) {
                if (g.redOffHeld == 0) g.redOffHeld = std::max(1u, g.seq);   // (RedTick puts it out)
            } else
            if (g.inCourse && (e.a >> 8) == g.area && g.courseFrames > 30 && ((g.momentary >> (e.a & 63)) & 1) == 0) WriteFlag(e.a & 0xFF, e.b != 0);
        }
        break;
    case kEvMidway:
        if (e.course == g.course) ApplyMidway(e);
        break;
    case kEvBlockUsed:
        if (e.course == g.course) BlockUsedThere(e);
        break;
    case kEvSpawn:
        if (e.course == g.course) g.spawns[ItemKey(e.slot, e.a & 0xFFFFFF)] = e;
        if (e.j != 1) ApplySpawn(e);
        break;
    case kEvShot:
        if ((e.b & 0xFFFF0000u) == kPSwitchTag) ApplyPSwitch(e);
        else if ((e.b & 0xFFFF0000u) == kDropTag) ApplyDrop(e);
        else if ((e.b & 0xFFFF0000u) == kHipQuakeTag) ApplyHipQuake(e);
        else if ((e.b & 0xFFFF0000u) == kSoundTag) ApplyWorldSounds(e);
        else if ((e.b & 0xFFFF0000u) == kGoneOffTag) ApplyGoneOff(e);
        else if (e.b == kClockTag) ApplyClock(e);
        else if ((e.b & 0xFFFF0000u) == kStepTag) ApplyStep(e);
        else if ((e.b & 0xFFFF0000u) == kDonutTag) ApplyDonut(e);
        else if ((e.b & 0xFFFF0000u) == kItemAskTag) ApplyItemAsk(e);
        else if ((e.b & 0xFFFF0000u) == kBossHitTag) ApplyHits(e);
        else if ((e.b & 0xFFFF0000u) == kIntroTag) ApplyIntro(e);
        else if ((e.b & 0xFFFF0000u) == kBlockHitTag) ApplyBlockHit(e);
        else ApplyShot(e);
        break;
    case kEvPlayerAct:
        ApplyPlayerAct(e);
        break;
    case kEvPlayerHit:
        ApplyPlayerHit(e);
        break;
    case kEvStarCoin:
        if (e.course == g.course && e.a < 3 && !g.starCoins[e.a]) {
            g.starCoins[e.a] = true;
            OLOG("online: player %d took star coin %u: ours too\n", e.slot + 1, e.a + 1);
            if (e.d == 1) {
                float fx, fy;
                std::memcpy(&fx, &e.b, 4);
                std::memcpy(&fy, &e.c, 4);
                const int area = static_cast<int>(e.e) - 1;
                g.starCoinsTakenAt.push_back({fx, fy, area});
                if (area < 0 || area == g.area) {
                    RemoveStarCoinNear(fx, fy, e.slot);
                } else {
                    OLOG("online: it was in area %d, we are in %d: kept out of there\n", area, g.area);
                }
            } else {
                OLOG("online: player %d's game sent no place for it (an older build?)\n", e.slot + 1);
            }
        }
        break;
    case kEvStart:
        for (uint32_t& c : g.clearedCourse) c = kNoCourse;
        g.pendingStart = e.course;
        g.startTries = 0;
        g.roomStart = true;
        g.ready = false;
        OnlineClient::SetReady(false, g.proposal);
        OLOG("online: the room starts course %d-%d\n", (e.course >> 8) + 1, (e.course & 0xFF) + 1);
        break;
    case kEvClear:
        OLOG("online: player %d cleared course %d-%d\n", e.slot + 1, (e.course >> 8) + 1, (e.course & 0xFF) + 1);
        if (e.slot >= 0 && e.slot < kMaxPlayers) g.clearedCourse[e.slot] = e.course;   // their time: score now
        break;
    default:
        break;
    }
}

// Bouncing off heads ends as in couch co-op: the one landed on is knocked down, and has to come to the ground before
// it can be up there again. Here each sees the other a moment late: just after a bounce, still where it was below, so
// the one knocked down landed on the one that had just bounced off it, and so on, higher and higher, for ever.
bool WeAreOnGround() {   // (on a Yoshi: when it is)
    if (!InRam(g.localPlayer)) return false;
    // (Its rider is on the ground all the time, sitting on it: the Yoshi's own feet count.)
    const uint32_t yoshi = RideYoshi(g.localPlayer);
    return (Memory::Read32((InRam(yoshi) ? yoshi : g.localPlayer) + 4308) & 1u) != 0;
}
void BounceTick(const OnlineClient::View& view) {
    const bool ground = WeAreOnGround();
    for (int i = 0; i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& p = view.peers[i];
        // (After five seconds in any case: hanging, swimming, flying on a Yoshi.)
        if (g.knockedBy[i] != 0 && (ground || g.seq - g.knockedBy[i] > 300)) g.knockedBy[i] = 0;
        // (On the ground: said after the bounce, not on its way since before it.)
        if (g.bouncedOff[i] != 0 && (!p.connected || p.samples == 0 ||
                                     ((p.recent[0].state.autoFlags & kAutoOnGround) != 0 && g.seq - g.bouncedOff[i] > 20) ||
                                     g.seq - g.bouncedOff[i] > 300)) g.bouncedOff[i] = 0;
    }
}
bool MayBounceOff(int puppet) {
    const int slot = ServerSlotOfPuppet(puppet);
    if (slot < 0 || slot >= kMaxPlayers) return true;
    // (The bounce under way is some frames on their head: not that one.)
    if (g.knockedBy[slot] == 0 && (g.bouncedOff[slot] == 0 || g.seq - g.bouncedOff[slot] < 15)) return true;
    if (g.headBounceLogs++ < 40) {
        OLOG("online: not off player %d's head again: %s\n", slot + 1,
             g.knockedBy[slot] != 0 ? "they knocked us down, we have not landed" : "they have not landed since");
    }
    return false;
}

// Another player stomped (1) or ground-pounded (2) this one, in that player's game: this game does
// what happens to its own player.
void ApplyPlayerHit(const Event& e) {
    if (!g.inCourse || e.course != g.course || static_cast<int>(e.a) != g.localSlot || !InRam(g.localPlayer)) return;
    const int puppet = PuppetOfSlot(e.slot);
    const uint32_t attacker = puppet >= 1 && puppet < kMaxPlayers ? g.puppets[puppet].actor : 0;
    if (e.b != 2 && e.slot >= 0 && e.slot < kMaxPlayers) {
        // We landed on them as well, before either heard of the other: the lower slot's counts.
        if (g.bouncedOff[e.slot] != 0 && g.seq - g.bouncedOff[e.slot] < 45 && g.localSlot < e.slot) {
            OLOG("online: player %d and we landed on each other at once: ours counts\n", e.slot + 1);
            return;
        }
        g.knockedBy[e.slot] = std::max(1u, g.seq);
    }
    ++g.gotHits;
    OLOG("online: player %d %s us\n", e.slot + 1, e.b == 2 ? "ground-pounded" : "stomped on");
    GuestCall call;
    call.c->gpr[3] = g.localPlayer;
    g.applyingRemote = true;
    if (e.b == 2) {
        // As dAcPy_c::ccCheckAttack does to the one under a ground pound.
        const uint32_t ridden = RideYoshi(g.localPlayer);
        uint32_t yoshiDamage = 0;
        const bool poundOnFoot = puppet >= 1 && puppet < kMaxPlayers && !g.puppets[puppet].riding;
        if (InRam(attacker) && ridden != 0 && poundOnFoot) {
            // On a Yoshi, pounded by one on foot, it is the Yoshi that is hit, in couch co-op: its rider is thrown off
            // it upwards and it runs away (and whoever pounded comes down on it and has it). Pounded by another Yoshi
            // the rider is knocked off flat and the Yoshi stays, which is what the player's own setDamage does. The
            // Yoshi's own, through its place in the table the player's is in.
            const uint32_t pt = Memory::Read32(g.localPlayer + 0x60), yt = Memory::Read32(ridden + 0x60);
            for (uint32_t i = 0; InRam(pt) && InRam(yt) && i < 512 && yoshiDamage == 0; ++i) {
                if (Memory::Read32(pt + 4 * i) == kFnPyDamage) yoshiDamage = Memory::Read32(yt + 4 * i);
            }
            if (yoshiDamage < 0x80004000u || yoshiDamage >= 0x80400000u || yoshiDamage == kFnPyDamage) yoshiDamage = 0;
        }
        if (yoshiDamage != 0) {
            call.c->gpr[3] = ridden;
            call.c->gpr[4] = attacker;
            call.c->gpr[5] = 0;
            const uint32_t took = call.Run(yoshiDamage);
            OLOG("online: ground pound taken on our Yoshi: %u (its setDamage %08X), now %s, we %s\n", took, yoshiDamage,
                 StateName(Memory::Read32(ridden + kPyStateNow)).c_str(), StateName(Memory::Read32(g.localPlayer + kPyStateNow)).c_str());
        } else if (InRam(attacker)) {
            call.c->gpr[4] = attacker;
            // Kind 3 (pressed down on the spot), as ccCheckAttack gives one on the ground or in the air; kind 5 (flung
            // off) only for one hanging, climbing or the like (status 51 to 55). Always 5 before: every player
            // ground-pounded flew off, which couch co-op only does to a climber.
            uint32_t kind = 3;
            for (uint32_t st : {54u, 51u, 52u, 55u, 53u}) if (PyStatus(g.localPlayer, st)) kind = kDamageVsPlHip;
            call.c->gpr[5] = kind;
            const uint32_t took = call.Run(kFnPyDamage);
            if (took != 0 && ridden != 0 && RideYoshi(g.localPlayer) == 0) {
                // Knocked off our Yoshi by another Yoshi's pound: from 12.5 px higher, as measured in couch co-op (there
                // the flight starts 11.6 above the saddle and lands three frames later than ours did).
                Memory::WriteFloat32(g.localPlayer + kActPos + 4, RdF(g.localPlayer + kActPos + 4) + 12.5f);
            }
            OLOG("online: ground pound taken: %u (kind %u, power-up now %u), our player was in %s\n", took, kind, Memory::Read32(g.localPlayer + kPyPowerup),
                 StateName(Memory::Read32(g.localPlayer + kPyStateNow)).c_str());
            if (took != 0) {
                GuestCall hip;
                hip.c->gpr[3] = g.localPlayer;
                hip.c->gpr[4] = attacker;
                hip.Run(kFnHipAttackDamagePlayer);
            }
        }
    } else {   // (on a Yoshi, as daYoshi_c::initStampReduction does it to its rider)
        call.Run(RideYoshi(g.localPlayer) != 0 ? kFnInitStampReduction : kFnStampReduction);
    }
    g.applyingRemote = false;
}

void SendPlayerHit(int puppet, uint32_t kind) {
    const int slot = ServerSlotOfPuppet(puppet);
    if (slot < 0 || g.seq - g.lastHitFrame[slot] < 20) return;   // one a touch
    g.lastHitFrame[slot] = g.seq;
    if (kind == 1) g.bouncedOff[slot] = std::max(1u, g.seq);
    Event e;
    e.type = kEvPlayerHit;
    e.course = g.course;
    e.a = static_cast<uint32_t>(slot);
    e.b = kind;
    OnlineClient::SendEvent(e);
    ++g.sentHits;
    OLOG("online: we %s player %d\n", kind == 2 ? "ground-pounded" : "stomped on", slot + 1);
    if (kind == 2 && puppet >= 1 && puppet < kMaxPlayers && g.puppets[puppet].riding && RideYoshi(g.localPlayer) == 0) {
        for (const auto& kv : g.yoshiRemoteSlot) {
            if (kv.second != slot || !RiddenElsewhere(kv.first)) continue;
            g.poundedYoshi = kv.first;
            g.poundedAt = g.seq;
            OLOG("online: their Yoshi %012llX is loose for us to land on\n", static_cast<unsigned long long>(kv.first));
            break;
        }
    }
}

// A boss room nobody is in (no other player of this course in this area as we come in): its bosses
// beaten there come back, as the room is new to whoever comes in (the rest of the course stays as it is
// while anyone is in it).
void RespawnBosses() {
    if (g.bossKeys.empty()) return;
    OnlineClient::View view;
    OnlineClient::GetView(view);
    for (int i = 0; i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& p = view.peers[i];
        if (i == view.localSlot || !p.connected || p.samples == 0) continue;
        const PlayerState& st = p.recent[0].state;
        if (st.course == g.course && st.area == g.area) return;   // someone is in there
    }
    // Every boss of this room, beaten or not, and however: a vanilla boss (a Koopaling...) often dies here
    // only by following its runner's game into its defeat, with no kill ever reported, so "killed" alone
    // misses it; what this game kept of its runner's last states would put it straight back into them.
    for (const uint64_t key : g.bossKeys) {
        if (static_cast<uint8_t>(key >> 48) != g.area) continue;
        const bool wasKilled = g.killed.erase(key) != 0;
        g.entityOwner.erase(key);
        g.entityGen.erase(key);
        g.genChangedAt.erase(key);
        g.nearerSince.erase(key);
        g.lastRemoteState.erase(key);
        g.lastAppliedState.erase(key);
        g.stateMismatch.erase(key);
        g.bossCheck.insert(key);
        g.respawned.insert(key);
        OLOG("online: boss %012llX back: nobody is in its room (%s)\n", static_cast<unsigned long long>(key),
             wasKilled ? "beaten" : "no defeat on record here");
    }
    g.bossCheckAt = g.bossCheck.empty() ? 0 : 180;
}

// Testing what a boss room does when it should have its boss again: whether the game made it.
void CheckBossesBack() {
    if (g.bossCheck.empty() || g.courseFrames != g.bossCheckAt) return;
    for (const uint64_t key : g.bossCheck) {
        auto f = g.keyToFlag.find(key);
        const uint32_t actor = f == g.keyToFlag.end() ? 0 : (g.flagToActor.count(f->second) ? g.flagToActor[f->second] : 0);
        if (InRam(actor)) {
            OLOG("online: boss %012llX is back (actor %08X, %s)\n", static_cast<unsigned long long>(key), actor,
                 StateName(EnemyState(actor)).c_str());
        } else {
            OLOG("online: boss %012llX NOT back after %u frames (sprite %s)\n", static_cast<unsigned long long>(key),
                 g.bossCheckAt, f == g.keyToFlag.end() ? "never made" : "made, actor gone");
        }
    }
    g.bossCheck.clear();
}

// In from outside the course (not another area of it): what this game knew of the course is dropped.
// The server hands back what still stands (kills, blocks, switches, star coins, midway...) while
// someone else is in it; a course everyone had left starts over, as the game's own does.
void EnterCourse(uint16_t course, bool fromOutside) {
    if (course != g.course || fromOutside) {
        g.killed.clear();
        g.seenDead.clear();
        g.bossKeys.clear();
        for (bool& c : g.starCoins) c = false;
        g.starCoinsTakenAt.clear();
        g.tiles.clear();
        g.tileAt.clear();
        g.ownTileAt.clear();
        g.usedAt.clear();
        g.usedBlocks.clear();
        g.pendingUsed.clear();
        g.spawns.clear();
        g.lateItemAt.clear();
        g.hatched.clear();
        g.yoshiEggWait.clear();
        g.yoshiThere.clear();
        g.yoshiOtherColour.clear();
        g.haveMidway = false;
        g.flags.clear();
        for (uint32_t& c : g.clearedCourse) c = kNoCourse;
    }
    g.cleared = false;
    g.course = course;
}

// ---- test script: NSMBW_ONLINE script=entry:frame:action/... at that many frames into the n-th
// time in a course: goto (to the other player furthest on), pit (into the bottom of the course) ----
// A teleport glides there over a second or two (the camera follows; in one jump the screen's edge
// would stop the player): up over the course, across, down. Its own track, through walls.
void Teleport(float x, float y) {
    if (!InRam(g.localPlayer)) return;
    g.glidePos[0] = RdF(g.localPlayer + kActPos);
    g.glidePos[1] = RdF(g.localPlayer + kActPos + 4);
    const float top = std::max(g.glidePos[1], y) + 160.0f;
    g.glidePath = {{g.glidePos[0], top}, {x, top}, {x, y}};
    g.gliding = true;
}

void Glide() {
    if (!InRam(g.localPlayer)) return;
    if (!g.gliding && g.glideHold > 0) {   // there: held a moment more, the camera catching up
        --g.glideHold;
        Memory::WriteFloat32(g.localPlayer + kActPos, g.glidePos[0]);
        Memory::WriteFloat32(g.localPlayer + kActPos + 4, g.glidePos[1]);
        Memory::WriteFloat32(g.localPlayer + kActSpeed, 0.0f);
        Memory::WriteFloat32(g.localPlayer + kActSpeed + 4, 0.0f);
        return;
    }
    if (!g.gliding) return;
    float step = 10.0f;
    while (step > 0.0f && !g.glidePath.empty()) {
        const float dx = g.glidePath.front().first - g.glidePos[0], dy = g.glidePath.front().second - g.glidePos[1];
        const float d = std::sqrt(dx * dx + dy * dy);
        if (d <= step) {
            g.glidePos[0] = g.glidePath.front().first;
            g.glidePos[1] = g.glidePath.front().second;
            g.glidePath.erase(g.glidePath.begin());
            step -= d;
        } else {
            g.glidePos[0] += dx / d * step;
            g.glidePos[1] += dy / d * step;
            step = 0.0f;
        }
    }
    Memory::WriteFloat32(g.localPlayer + kActPos, g.glidePos[0]);
    Memory::WriteFloat32(g.localPlayer + kActPos + 4, g.glidePos[1]);
    Memory::WriteFloat32(g.localPlayer + kActSpeed, 0.0f);
    Memory::WriteFloat32(g.localPlayer + kActSpeed + 4, 0.0f);
    if (const uint32_t y = RideYoshi(g.localPlayer); InRam(y)) {   // riding: the Yoshi carries us
        Memory::WriteFloat32(y + kActPos, g.glidePos[0]);
        Memory::WriteFloat32(y + kActPos + 4, g.glidePos[1] - 8.0f);
        Memory::WriteFloat32(y + kActSpeed, 0.0f);
        Memory::WriteFloat32(y + kActSpeed + 4, 0.0f);
    }
    if (g.glidePath.empty()) {
        g.gliding = false;
        g.glideHold = g.glideHoldFor;
        OLOG("online: test: arrived at %.0f,%.0f\n", g.glidePos[0], g.glidePos[1]);
    }
}

// Testing (tour=1): flown through the course, through walls and over pits: to the flagpole when this
// area has one, else on to the right; after two minutes (no flagpole reached: a castle, a goal in
// another area) into the pit, and on to the next course from the map.
void Tour() {
    if (!g.tour || !InRam(g.localPlayer)) return;
    if (g.tourCourse != g.course) {
        g.tourCourse = g.course;
        g.tourStart = g.courseFrames;
        g.tourStep = 0;
        g.tourStuck = 0;
        g.tourPit = false;
        OLOG("online: tour: course %d-%d in, area %d\n", (g.course >> 8) + 1, (g.course & 0xFF) + 1, g.area);
    }
    if (!g.tourPit && g.courseFrames % 240 == 0) {   // a star now and then: enemies don't end the flight
        GuestCall star;
        star.c->gpr[3] = g.localPlayer;
        star.c->gpr[4] = 0;
        star.c->gpr[5] = 600;
        star.Run(0x80145B50u);   // dAcPy_c::setStar(StarSet_e, int frames) (daPlBase_c's own, 0x80058190, does nothing)
    }
    if (g.gliding || g.courseFrames - g.tourStep < 20 || g.tourPit) return;
    g.tourStep = g.courseFrames;
    const float x = RdF(g.localPlayer + kActPos), y = RdF(g.localPlayer + kActPos + 4);
    if (g.courseFrames - g.tourStart > 60 * 120) {
        OLOG("online: tour: no flagpole reached in 2 minutes (at %.0f,%.0f, area %d): into the pit\n", x, y, g.area);
        g.tourPit = true;
        g.glidePos[0] = x;
        g.glidePos[1] = y;
        g.glidePath = {{x, y - 900.0f}};
        g.gliding = true;
        g.glideHoldFor = 0;
        return;
    }
    uint32_t pole = 0;
    for (const auto& [flag, actor] : g.flagToActor) {
        if (InRam(actor) && Profile(actor) == kProfileGoalPole && Memory::Read32(actor + kActSpawnFlag) == flag) pole = actor;
    }
    if (pole != 0) {
        const float px = RdF(pole + kActPos), py = RdF(pole + kActPos + 4);
        if (std::fabs(px - x) < 24.0f && std::fabs(py + 64.0f - y) < 48.0f) return;   // there: the goal takes over
        OLOG("online: tour: to the flagpole at %.0f,%.0f from %.0f,%.0f\n", px, py, x, y);
        g.glidePos[0] = x;
        g.glidePos[1] = y;
        g.glidePath = {{x, std::max(y, py + 64.0f)}, {px - 4.0f, std::max(y, py + 64.0f)}, {px - 4.0f, py + 64.0f}};
        g.gliding = true;
        g.glideHoldFor = 0;
        return;
    }
    // No flagpole here: levitate on to the right (held there between moves, not falling).
    g.tourStuck = x - g.tourLastX < 8.0f ? g.tourStuck + 1 : 0;
    g.tourLastX = x;
    g.glidePos[0] = x;
    g.glidePos[1] = y;
    g.glidePath = {{x + 160.0f, y}};
    g.gliding = true;
    g.glideHoldFor = 30;
}

constexpr uint32_t kPyNoDamage = 4212;   // daPlBase_c: frames it blinks and is not hurt
constexpr uint32_t kArenaBox = 300, kArenaFrom = 150;   // frames a box, and before the first
constexpr int kArenaBoxesMost = 10;
void Arena() {
    if (g.arena <= 0 || !InRam(g.localPlayer) || g.localDead) return;
    if (g.arenaCourse != g.course) {
        g.arenaCourse = g.course; for (uint32_t i = 0; i < 4; ++i) Memory::Write32(kPlayerRest + 4 * i, 50);
        OLOG("online: arena: level %d-%d in (t=%lld)\n", (g.course >> 8) + 1, (g.course & 0xFF) + 1, WallMs());
    }
    Memory::Write32(g.localPlayer + kPyNoDamage, 300);
    const uint32_t f = g.courseFrames;
    if (f < kArenaFrom) return;
    const int box = static_cast<int>((f - kArenaFrom) / kArenaBox);
    const uint32_t at = (f - kArenaFrom) % kArenaBox;
    const bool real = !g.arenaSpots.empty();
    const auto spot = real ? g.arenaSpots[std::min<size_t>(static_cast<size_t>(box), g.arenaSpots.size() - 1)] : std::pair<float, float>();
    const float ground = real ? spot.second : -44.0f * 16.0f;
    const float mid = real ? spot.first : (40.0f + 22.0f * static_cast<float>(box)) * 16.0f + 8.0f;
    if (real && box >= g.arenaBoxes) {
        if (box == g.arenaBoxes && at == 0) OLOG("online: arena: level %d-%d done (t=%lld)\n", (g.course >> 8) + 1, (g.course & 0xFF) + 1, WallMs());
        return;
    }
    if (box >= g.arenaBoxes) {
        if (box == g.arenaBoxes && at == 0) {
            OLOG("online: arena: level %d-%d done (t=%lld)\n", (g.course >> 8) + 1, (g.course & 0xFF) + 1, WallMs());
            const float x = RdF(g.localPlayer + kActPos), y = RdF(g.localPlayer + kActPos + 4);
            g.glidePos[0] = x;
            g.glidePos[1] = y;
            g.glidePath = {{x, y - 900.0f}};
            g.gliding = true;
            g.glideHoldFor = 0;
        }
        return;
    }
    Memory::Write32(g.localPlayer + kPyNoDamage, 300);
    if (at == 0) {
        OLOG("online: arena: box %d (t=%lld)\n", box, WallMs());
        Teleport(mid + (g.arenaStand ? 0.0f : (g.localSlot == 0 ? -88.0f : 88.0f) * (real ? 0.6f : 1.0f)), ground + (real && !g.arenaStand ? 40.0f : 4.0f));
        g.glideHoldFor = real && !g.arenaStand ? 400 : 0;   // (held in the air there: it may be over a pit)
    }
    if (g.arenaRide) {   // held in the middle of the screen, as it scrolls by itself
        const uint32_t param = Memory::Read32(kBgParameter);
        if (InRam(param)) {
            Memory::WriteFloat32(g.localPlayer + kActPos, RdF(param + 0x38) + RdF(param + 0x40) * (g.localSlot == 0 ? 0.35f : 0.6f));
            Memory::WriteFloat32(g.localPlayer + kActPos + 4, RdF(param + 0x3C) - RdF(param + 0x44) * 0.4f);
            Memory::WriteFloat32(g.localPlayer + kActSpeed, 0.0f);
            Memory::WriteFloat32(g.localPlayer + kActSpeed + 4, 0.0f);
        }
        g.glideHold = 0;
        g.gliding = g.arenaBack = false;
        return;
    }
    if (at != 0 && (g.arenaBack || (real && !g.arenaStand && at == 262))) {   // back to the stop, after a death let be or a touch
        g.arenaBack = false;
        g.stompFrames = 0;
        Teleport(mid + (g.localSlot == 0 ? -53.0f : 53.0f), ground + 40.0f);
        g.glideHoldFor = 400;
    }
    if (g.arenaStand || g.localSlot != box % 2 || (at != 170 && at != 235)) return;   // one of them: on its head, then held on it
    uint32_t target = 0;
    float best = 170.0f;
    for (const auto& [flag, a] : g.flagToActor) {
        if (!InRam(a) || Memory::Read32(a + kActSpawnFlag) != flag || Memory::Read8(a + kEnDead) != 0) continue;
        if (RdF(a + kActPos + 4) < ground - 24.0f || RdF(a + kActPos + 4) > ground + 200.0f) continue;   // fallen, or far up
        const float d = std::fabs(RdF(a + kActPos) - mid);
        if (d < best) { best = d; target = a; }
    }
    if (target == 0) return;
    if (real) g.glideHold = 0;
    OLOG("online: arena: %s profile %u at %.0f,%.0f\n", at == 170 ? "on" : "touch", Profile(target), RdF(target + kActPos), RdF(target + kActPos + 4));
    g.stompLift = at == 170 ? 28.0f : -8.0f;
    g.stompTarget = target;
    g.stompFrames = 10;
}

void StompBoss() {
    if (g.stomp <= 0 || !InRam(g.localPlayer) || g.localDead) return;
    Memory::Write32(g.localPlayer + kPyNoDamage, 300);
    if (const uint32_t p2 = g.coop && g.autopilot != 12 ? GetPlayer(1) : 0; InRam(p2)) Memory::Write32(p2 + kPyNoDamage, 300);
    if (g.bossLife > 0 && g.courseFrames == 120) {
        for (const auto& [flag, actor] : g.flagToActor) {
            if (!InRam(actor) || Memory::Read32(actor + 0x60) != kCaptainBowserVt) continue;
            Memory::Write32(actor + 1324, static_cast<uint32_t>(g.bossLife));
            Memory::Write32(actor + 5872, static_cast<uint32_t>(g.bossLife));
        }
    }
    if (g.coop && g.autopilot >= 11 && g.courseFrames > 100 && g.courseFrames % 15 == 0) {   // both in a clown car
        const uint32_t cars[2] = {CarOf(0), CarOf(1)}, who[2] = {GetPlayer(0), GetPlayer(1)};
        for (int i = 0; i < 2; ++i) {
            const auto rides = [&](uint32_t car) { return car != 0 && Memory::Read32(car + kCarRider) == who[i]; };
            if (who[i] == 0 || rides(cars[0]) || rides(cars[1])) continue;
            const uint32_t car = cars[0] != 0 && Memory::Read32(cars[0] + kCarRider) == 0 ? cars[0] : cars[1];
            if (car == 0 || Memory::Read32(car + kCarRider) != 0) continue;
            Memory::WriteFloat32(who[i] + kActPos, RdF(car + kActPos));
            Memory::WriteFloat32(who[i] + kActPos + 4, RdF(car + kActPos + 4) + 8.0f);
            GuestCall sit;
            sit.c->gpr[3] = car;
            sit.c->gpr[4] = who[i];
            sit.Run(0x80810D80u);
            OLOG("online: test: player %d seated in a clown car\n", i + 1);
        }
    }
    const uint32_t f = g.courseFrames;
    if (f < 900 || f % static_cast<uint32_t>(g.stomp) != 0) return;
    const int turn = static_cast<int>(f / static_cast<uint32_t>(g.stomp)) % 2;
    for (const auto& [flag, a] : g.flagToActor) {
        if (!InRam(a) || Memory::Read32(a + kActSpawnFlag) != flag || !IsBoss(a) || Memory::Read8(a + kEnDead) != 0) continue;
        OLOG("online: stomp: %s, boss %u at %.0f,%.0f %s (player at %.0f,%.0f) intro %d\n", turn == g.localSlot ? "ours" : "theirs", Profile(a),
             RdF(a + kActPos), RdF(a + kActPos + 4), StateName(EnemyState(a)).c_str(), RdF(g.localPlayer + kActPos),
             RdF(g.localPlayer + kActPos + 4), g.introPhase);
        if (turn != g.localSlot || g.introPhase == 1) return;
        g.stompLift = 40.0f;
        g.stompTarget = a;
        g.stompFrames = 10;
        return;
    }
}

void RunScript(const OnlineClient::View& view) {
    Arena();
    StompBoss();
    Glide();
    Tour();
    if (const uint32_t y = InRam(g.localPlayer) ? RideYoshi(g.localPlayer) : 0; g.traceProfile == 5 && InRam(y)) {
        const uint32_t mdl = Memory::Read32(y + kYoshiMdl);
        if (g.tongueDiffAt == 0 && g.courseFrames % 20 == 0 && InRam(mdl) && Memory::Read32(mdl + kYoshiMdlMouth) == 0) {
            g.tongueSnap.resize((0x1800 + 0x600) / 4);
            for (uint32_t i = 0; i < 0x1800 / 4; ++i) g.tongueSnap[i] = Memory::Read32(y + 4 * i);
            for (uint32_t i = 0; i < 0x600 / 4; ++i) g.tongueSnap[0x1800 / 4 + i] = Memory::Read32(mdl + 4 * i);
        }
        if (g.tongueOwnAt != 0 && g.courseFrames >= g.tongueOwnAt && InRam(mdl)) {
            g.tongueOwnAt = 0;
            OLOG("online: tongue7 own mouth %u len %08X %08X %08X eat %08X\n", Memory::Read32(mdl + kYoshiMdlMouth),
                 Memory::Read32(mdl + 0x298), Memory::Read32(mdl + 0x29C), Memory::Read32(mdl + 0x2A0), Memory::Read32(y + kYoshiEatStateNow));
        }
        if (g.tongueDiffAt != 0 && g.courseFrames >= g.tongueDiffAt && !g.tongueSnap.empty() && InRam(mdl)) {
            g.tongueDiffAt = 0;
            for (uint32_t i = 0; i < g.tongueSnap.size(); ++i) {
                const bool inMdl = i >= 0x1800 / 4;
                const uint32_t off = inMdl ? 4 * i - 0x1800 : 4 * i;
                const uint32_t now = Memory::Read32((inMdl ? mdl : y) + off);
                if (now != g.tongueSnap[i]) OLOG("online: tonguediff %s+0x%04X %08X -> %08X\n", inMdl ? "mdl" : "yoshi", off, g.tongueSnap[i], now);
            }
            OLOG("online: tonguediff done\n");
        }
    }
    const uint32_t since = g.courseFrames - g.lastStepFrame;
    if (g.lastStepFrame != 0 && since < 480 && (since < 180 ? since % 6 == 0 : since % 30 == 0) && InRam(g.localPlayer)) {
        float lead = 0.0f, leadY = 0.0f;
        for (const Puppet& p : g.puppets) {
            if (p.actor != 0 && p.shown && RdF(p.actor + kActPos) >= lead) {
                lead = RdF(p.actor + kActPos);
                leadY = RdF(p.actor + kActPos + 4);
            }
        }
        OLOG("online: test: at %.0f,%.0f (other at %.0f,%.0f) status+8 %08X yoshi %08X\n", RdF(g.localPlayer + kActPos),
             RdF(g.localPlayer + kActPos + 4), lead, leadY, Memory::Read32(g.localPlayer + 0x1014 + 8), RideYoshi(g.localPlayer));
        if (g.carriedPuppet > 0 && InRam(g.puppets[g.carriedPuppet].actor)) {
            const uint32_t a = g.puppets[g.carriedPuppet].actor;
            OLOG("online: test: holding player at %.1f,%.1f, we at %.1f,%.1f\n", RdF(a + kActPos), RdF(a + kActPos + 4),
                 RdF(g.localPlayer + kActPos), RdF(g.localPlayer + kActPos + 4));
        }
    }
    if (g.traceProfile == 5 && g.courseFrames % 30 == 0) {   // testing: Yoshis and players, to compare games
        const long long t = WallMs();
        auto riderOf = [&](uint32_t yoshi) -> int {
            if (InRam(g.localPlayer) && RideYoshi(g.localPlayer) == yoshi) return g.localSlot + 1;
            for (int i = 1; i < kMaxPlayers; ++i) {
                const uint32_t pa = g.puppets[i].actor;
                if (!InRam(pa) || !g.puppets[i].shown) continue;
                if ((Memory::Read32(pa + kPyStatus + 8) & kRideYoshiBit) != 0 && Memory::Read32(pa + 4104) == Memory::Read32(yoshi))
                    return ServerSlotOfPuppet(i) + 1;
            }
            return 0;
        };
        for (const auto& [key, yoshi] : g.yoshis) {
            if (!InRam(yoshi)) continue;
            const uint32_t mdl = Memory::Read32(yoshi + kYoshiMdl);
            OLOG("online: ysnap %lld %012llX %.1f %.1f d%u a%d r%d m%u s%08X\n", t, static_cast<unsigned long long>(key),
                 RdF(yoshi + kActPos), RdF(yoshi + kActPos + 4), Memory::Read8(yoshi + kActDirection),
                 InRam(mdl) ? static_cast<int>(Memory::Read32(mdl + kMdlAnm)) : -2, riderOf(yoshi),
                 InRam(mdl) ? (Memory::Read32(mdl + kYoshiMdlMouth) == kYoshiMouthIn ? 1u : 0u) : 0u,
                 g.yoshiSettings[key]);
        }
        if (InRam(g.localPlayer)) {
            const uint32_t mdl = Memory::Read32(g.localPlayer + kPyMdl);
            OLOG("online: psnap %lld P%d %.1f %.1f d%u a%d v1\n", t, g.localSlot + 1, RdF(g.localPlayer + kActPos),
                 RdF(g.localPlayer + kActPos + 4), Memory::Read8(g.localPlayer + kActDirection),
                 InRam(mdl) ? static_cast<int>(Memory::Read32(mdl + kMdlAnm)) : -2);
        }
        for (int i = 1; i < kMaxPlayers; ++i) {
            const uint32_t pa = g.puppets[i].actor;
            if (!InRam(pa) || ServerSlotOfPuppet(i) < 0) continue;
            const uint32_t mdl = Memory::Read32(pa + kPyMdl);
            OLOG("online: psnap %lld P%d %.1f %.1f d%u a%d v%d\n", t, ServerSlotOfPuppet(i) + 1, RdF(pa + kActPos),
                 RdF(pa + kActPos + 4), Memory::Read8(pa + kActDirection),
                 InRam(mdl) ? static_cast<int>(Memory::Read32(mdl + kMdlAnm)) : -2, g.puppets[i].shown ? 1 : 0);
        }
    }
    if ((g.traceProfile == 6 && g.courseFrames % 3 == 0) || g.traceProfile == 7) {   // testing: every Yoshi and player, to compare games (7: every frame)
        const long long t = WallMs();
        std::string all;
        char line[260];
        static std::unordered_set<uint32_t> named;
        const auto name = [&](uint32_t st) {
            if (st != 0 && named.insert(st).second) OLOG("online: test: state %08X is %s\n", st, StateName(st).c_str());
        };
        const auto who = [&](uint32_t id) {   // whose id: a player's number as the server has it (0: nobody)
            if (id == 0) return 0;
            if (InRam(g.localPlayer) && Memory::Read32(g.localPlayer) == id) return g.localSlot + 1;
            for (int i = 1; i < kMaxPlayers; ++i) {
                if (InRam(g.puppets[i].actor) && Memory::Read32(g.puppets[i].actor) == id) return ServerSlotOfPuppet(i) + 1;
            }
            return 99;
        };
        const auto frameOf = [&](uint32_t mdl) {
            GuestCall f;
            f.c->gpr[3] = mdl + kMdlBanm;
            if (!InRam(mdl) || !BanmOk(f.c->gpr[3])) return 0.0;
            f.Run(kFnBanmGetFrame);
            return f.c->fpr[1].d;
        };
        std::vector<std::pair<uint64_t, uint32_t>> yoshis(g.yoshis.begin(), g.yoshis.end());
        if (g.coop) {   // couch co-op: every Yoshi there is, by its id; and both players
            yoshis.clear();
            int left = 600;
            for (uint32_t a = 0; left-- > 0;) {
                GuestCall next;
                next.c->gpr[3] = 2;
                next.c->gpr[4] = a;
                a = next.Run(0x80162DB0u);
                if (!InRam(a)) break;
                if (Profile(a) == kProfileYoshi) yoshis.emplace_back(Memory::Read32(a), a);
            }
        }
        const auto whoCoop = [&](uint32_t id) {
            if (id == 0) return 0;
            for (int i = 0; i < 2; ++i) { const uint32_t pl = GetPlayer(i); if (InRam(pl) && Memory::Read32(pl) == id) return i + 1; }
            return 99;
        };
        for (const auto& [key, y] : yoshis) {
            if (!InRam(y)) continue;
            const uint32_t mdl = Memory::Read32(y + kYoshiMdl);
            const uint32_t st = Memory::Read32(y + kPyStateNow), eat = Memory::Read32(y + kYoshiEatStateNow);
            name(st); name(eat);
            std::snprintf(line, sizeof(line), "[" RT_TAG_RUNTIME "] online: ysnap %lld %012llX %.1f %.1f z%.0f v%.2f,%.2f d%u ay%04X s%08X e%08X r%d in%d a%d f%.1f m%u fl%08X sc%.2f\n", t,
                 static_cast<unsigned long long>(key), RdF(y + kActPos), RdF(y + kActPos + 4), RdF(y + kActPos + 8), RdF(y + kActSpeed),
                 RdF(y + kActSpeed + 4), Memory::Read8(y + kActDirection), Memory::Read16(y + kActAngle + 2), st, eat,
                 g.coop ? whoCoop(Memory::Read32(y + kYoshiRider)) : who(Memory::Read32(y + kYoshiRider)),
                 g.coop ? whoCoop(Memory::Read32(y + kYoshiEating)) : who(Memory::Read32(y + kYoshiEating)),
                 InRam(mdl) ? static_cast<int>(Memory::Read32(mdl + kMdlAnm)) : -2, frameOf(mdl),
                 InRam(mdl) ? Memory::Read32(mdl + kYoshiMdlMouth) : 0, InRam(mdl) ? Memory::Read32(mdl + kYoshiMdlFlags) : 0, RdF(y + 0xDC));
            all += line;
        }
        for (int i = 0; i < kMaxPlayers; ++i) {
            const uint32_t pa = g.coop ? (i < 2 ? GetPlayer(i) : 0) : i == 0 ? g.localPlayer : g.puppets[i].actor;
            const int slot = g.coop ? i : i == 0 ? g.localSlot : ServerSlotOfPuppet(i);
            if (!InRam(pa) || slot < 0) continue;
            const uint32_t mdl = Memory::Read32(pa + kPyMdl);
            const uint32_t st = Memory::Read32(pa + kPyStateNow);
            if (i == 0 || g.coop) name(st);
            const int anm = InRam(mdl) ? static_cast<int>(Memory::Read32(mdl + kMdlAnm)) : -2;
            std::snprintf(line, sizeof(line), "[" RT_TAG_RUNTIME "] online: plsnap %lld P%d %s %.1f %.1f z%.0f d%u s%08X a%d ra%d ride%u on%d v%d pw%u\n", t, slot + 1,
                 i == 0 || g.coop ? "own" : "copy", RdF(pa + kActPos), RdF(pa + kActPos + 4), RdF(pa + kActPos + 8), Memory::Read8(pa + kActDirection), i == 0 || g.coop ? st : 0, anm,
                 InRam(mdl) && anm == -1 ? static_cast<int>(Memory::Read32(mdl + kMdlRideAnm)) : -1,
                 (Memory::Read32(pa + kPyStatus + 8) & kRideYoshiBit) != 0 ? 1 : 0, static_cast<int>(Memory::Read32(pa + kPyCarriedBy) != 0),
                 i == 0 || g.coop ? 1 : (g.puppets[i].shown ? 1 : 0), Memory::Read32(pa + kPyPowerup));
            all += line;
        }
        // (and the Koopas and Goombas: what a Yoshi eats)
        for (const auto& [flag, actor] : g.flagToActor) {
            if (!InRam(actor) || Memory::Read32(actor + kActSpawnFlag) != flag) continue;
            const uint16_t pr = Profile(actor);
            if (pr != 54 && pr != 51 && pr != kProfileRedCoin && pr != kProfileRedRing) continue;
            const uint64_t key = g.flagToKey[flag];
            auto own = g.entityOwner.find(key);
            const uint32_t st = EnemyState(actor);
            name(st);
            std::snprintf(line, sizeof(line), "[" RT_TAG_RUNTIME "] online: ensnap %lld %012llX p%u %.1f %.1f v%.2f,%.2f d%u s%08X by%d vis%u\n", t,
                 static_cast<unsigned long long>(key), pr, RdF(actor + kActPos), RdF(actor + kActPos + 4), RdF(actor + kActSpeed), RdF(actor + kActSpeed + 4),
                 Memory::Read8(actor + kActDirection), st, own != g.entityOwner.end() ? static_cast<int>(own->second) + 1 : 0, Memory::Read8(actor + 0x125));
            all += line;
        }
        if (!all.empty()) { std::fwrite(all.data(), 1, all.size(), stderr); }
    }
    if (g.traceProfile == 4 && g.courseFrames % 15 == 0) {   // testing: every course object, to compare games
        const long long t = WallMs();
        std::string all;   // (written in one go: the log is not buffered, a write a line held the frame up)
        char line[200];
        for (const auto& [flag, actor] : g.flagToActor) {
            if (!InRam(actor) || Memory::Read32(actor + kActSpawnFlag) != flag) continue;
            const uint64_t key = g.flagToKey[flag];
            auto own = g.entityOwner.find(key);
            static std::unordered_set<uint32_t> named;   // (each state's name once: what the numbers below stand for)
            if (const uint32_t st = EnemyState(actor); st != 0 && named.insert(st).second) {
                OLOG("online: test: state %08X is %s (profile %u, kind %u, marked dead %u)\n", st, StateName(st).c_str(), Profile(actor),
                     Memory::Read8(actor + kActKind), Memory::Read8(actor + kEnDead));
            }
            std::snprintf(line, sizeof(line), "[" RT_TAG_RUNTIME "] online: snap %lld %012llX p%u k%u %.2f %.2f s%08X o%d a%04X\n", t, static_cast<unsigned long long>(key),
                 Profile(actor), Memory::Read8(actor + kActKind), RdF(actor + kActPos), RdF(actor + kActPos + 4),
                 EnemyState(actor), own == g.entityOwner.end() ? 0 : own->second + 1, Memory::Read16(actor + kActAngle + 4));
            all += line;
        }
        // And all that has no place in the course (thrown, let out, dropped): each game's own, unless shared some way.
        int left = 600;
        for (uint32_t a = 0; left-- > 0;) {
            GuestCall next;
            next.c->gpr[3] = 2;
            next.c->gpr[4] = a;
            a = next.Run(0x80162DB0u);   // fManager_c::searchBaseByGroupType
            if (!InRam(a)) break;
            const uint32_t flag = Memory::Read32(a + kActSpawnFlag);
            auto f = g.flagToActor.find(flag);
            const uint16_t p = Profile(a);
            if ((f != g.flagToActor.end() && f->second == a) || p == kProfilePlayer) continue;
            std::snprintf(line, sizeof(line), "[" RT_TAG_RUNTIME "] online: loose %lld %08X p%u k%u %.1f %.1f s%08X i%d\n", t, Memory::Read32(a), p,
                          Memory::Read8(a + kActKind), RdF(a + kActPos), RdF(a + kActPos + 4), Memory::Read8(a + kActKind) == kKindEnemy ? EnemyState(a) : 0,
                          g.actorToNet.count(a) != 0 ? 1 : 0);
            all += line;
        }
        std::fwrite(all.data(), 1, all.size(), stderr);
    }
    if (g.traceProfile == 8 && g.courseFrames % 15 == 0) {   // testing: every actor there is, the course's or not (couch and online side by side)
        std::string all;
        char line[200];
        const uint32_t bg = Memory::Read32(kBgParameter);
        std::snprintf(line, sizeof(line), "[" RT_TAG_RUNTIME "] online: census %u t%lld screen %.0f %.0f %.0f %.0f\n", g.courseFrames, WallMs(),
             InRam(bg) ? RdF(bg + 0x38) : 0.0f, InRam(bg) ? RdF(bg + 0x3C) : 0.0f, InRam(bg) ? RdF(bg + 0x40) : 0.0f, InRam(bg) ? RdF(bg + 0x44) : 0.0f);
        all += line;
        for (uint32_t prof = 0; prof < 760; ++prof) {
            uint32_t a = 0;
            for (int n = 0; n < 24; ++n) {
                GuestCall find;
                find.c->gpr[3] = prof;
                find.c->gpr[4] = a;
                a = find.Run(0x80162D50u);   // fManager_c::searchBaseByProfName
                if (!InRam(a)) break;
                if (Memory::Read8(a + 14) != 2) continue;   // (actors only)
                std::snprintf(line, sizeof(line), "[" RT_TAG_RUNTIME "] online: cen %u p%u %08X %.0f %.0f sp %.1f %.1f s%08X id%X v%u\n", g.courseFrames, prof, Memory::Read32(a + 4),
                     RdF(a + kActPos), RdF(a + kActPos + 4), RdF(a + kActSpeed), RdF(a + kActSpeed + 4), EnemyState(a), Memory::Read32(a), Memory::Read8(a + 292));
                all += line;
                if (prof == 299 || prof == 13 || prof == 221) {
                    std::snprintf(line, sizeof(line), "[" RT_TAG_RUNTIME "] online: more %u p%u id%X angle %04X %04X %04X dir %u kind %u flag %08X key %d shown %u\n", g.courseFrames, prof, Memory::Read32(a),
                         Memory::Read16(a + 256), Memory::Read16(a + 258), Memory::Read16(a + 260), Memory::Read8(a + 840), Memory::Read8(a + kActKind),
                         Memory::Read32(a + kActSpawnFlag), g.flagToKey.count(Memory::Read32(a + kActSpawnFlag)) != 0 ? 1 : 0, Memory::Read8(a + 292));
                    all += line;
                }
                if (prof == 13 && Memory::Read32(a + 4) < 2) {
                    const uint32_t mdl = Memory::Read32(a + kPyMdl);
                    std::snprintf(line, sizeof(line), "[" RT_TAG_RUNTIME "] online: rider %u id%X char %u anim %d model at %.1f,%.1f,%.1f scale %.2f rides %d 126 %d 147 %d 77 %d\n", g.courseFrames, Memory::Read32(a),
                         Memory::Read32(a + kPyCharacter), InRam(mdl) ? static_cast<int>(Memory::Read32(mdl + kMdlAnm)) : -1, RdF(a + 124 + 12), RdF(a + 124 + 28), RdF(a + 124 + 44), RdF(a + 220),
                         PyStatus(a, 79), PyStatus(a, 126), PyStatus(a, 147), PyStatus(a, 77));
                    all += line;
                }
                if (Memory::Read32(a + 0x60) == kCaptainBowserVt) {
                    std::snprintf(line, sizeof(line), "[" RT_TAG_RUNTIME "] online: bowser %u life %d %s\n", g.courseFrames, static_cast<int32_t>(Memory::Read32(a + 1324)), StateName(EnemyState(a)).c_str());
                    all += line;
                }
            }
        }
        std::fwrite(all.data(), 1, all.size(), stderr);
    }
    if (g.traceProfile != 0 && g.traceProfile != 4 && g.traceProfile != 8 && g.courseFrames % 20 == 0) {   // testing: where actors of one profile are
        int n = 0;
        for (const auto& [flag, actor] : g.flagToActor) {
            if (!InRam(actor) || Profile(actor) != g.traceProfile || ++n > 3) continue;
            const uint64_t key = g.flagToKey[flag];
            auto own = g.entityOwner.find(key);
            OLOG("online: trace %012llX at %.2f,%.2f speed %.2f,%.2f owner %d\n", static_cast<unsigned long long>(key),
                 RdF(actor + kActPos), RdF(actor + kActPos + 4), RdF(actor + kActSpeed), RdF(actor + kActSpeed + 4),
                 own == g.entityOwner.end() ? -1 : own->second + 1);
        }
    }
    if (g.traceProfile == 3 && g.courseFrames % 20 == 0 && InRam(g.localPlayer) && InRam(g.puppets[1].actor)) {
        GuestCall call;
        call.c->gpr[3] = g.puppets[1].actor;
        const uint32_t ok = call.Run(0x8012F1A0);
        auto status = [&](uint32_t bit) {
            GuestCall c2;
            c2.c->gpr[3] = g.puppets[1].actor;
            c2.c->gpr[4] = bit;
            return c2.Run(0x80056CF0);
        };
        GuestCall cd;
        cd.c->gpr[3] = g.puppets[1].actor;
        const uint32_t demo = cd.Run(0x8004DD00);
        OLOG("online: lift: demo %u, +4104 %08X, status 147 %u 4 %u 6 %u 8 %u\n", demo,
             Memory::Read32(g.puppets[1].actor + 4104), status(147), status(4), status(6), status(8));
        OLOG("online: lift: puppet 1 liftable %u, bits %08X %08X %08X %08X; our carry %08X reserve %08X\n", ok,
             Memory::Read32(g.puppets[1].actor + 4116), Memory::Read32(g.puppets[1].actor + 4120),
             Memory::Read32(g.puppets[1].actor + 4124), Memory::Read32(g.puppets[1].actor + 4128),
             Memory::Read32(g.localPlayer + 10872), Memory::Read32(g.localPlayer + 10876));
    }
    if (g.traceProfile == 3 && InRam(g.puppets[1].actor) && (g.entryFrames == 350 || g.entryFrames == 750)) {
        // testing: what a lift and throw leave changed in the stand-in and in our player
        static std::vector<uint32_t> before[2];
        for (int w = 0; w < 2; ++w) {
            const uint32_t a = w == 0 ? g.puppets[1].actor : g.localPlayer;
            std::vector<uint32_t> now(0x2C00 / 4);
            for (size_t i = 0; i < now.size(); ++i) now[i] = Memory::Read32(a + 4 * static_cast<uint32_t>(i));
            if (g.entryFrames == 750 && before[w].size() == now.size()) {
                int n = 0;
                for (size_t i = 0; i < now.size() && n < 120; ++i) {
                    if (now[i] == before[w][i]) continue;
                    ++n;
                    OLOG("online: diff %s +%04X: %08X -> %08X\n", w == 0 ? "puppet" : "us", static_cast<unsigned>(i * 4),
                         before[w][i], now[i]);
                }
            }
            before[w] = now;
        }
    }
    if (g.traceProfile == 3 && g.courseFrames % 300 == 100 && InRam(g.localPlayer)) {   // testing: eat fields
        for (int i = 0; i < kMaxPlayers; ++i) {
            const uint32_t a = i == 0 ? g.localPlayer : g.puppets[i].actor;
            if (!InRam(a)) continue;
            char line[256];
            int at = std::snprintf(line, sizeof(line), "online: eat fields %s:", i == 0 ? "us" : "puppet");
            for (uint32_t off = 0x360; off < 0x390; off += 4) at += std::snprintf(line + at, sizeof(line) - at, " %08X", Memory::Read32(a + off));
            OLOG("%s\n", line);
        }
    }
    if (g.stompFrames > 0 && InRam(g.stompTarget) && InRam(g.localPlayer)) {
        --g.stompFrames;
        Memory::WriteFloat32(g.localPlayer + kActPos, RdF(g.stompTarget + kActPos));
        Memory::WriteFloat32(g.localPlayer + kActPos + 4, RdF(g.stompTarget + kActPos + 4) + g.stompLift);
        Memory::WriteFloat32(g.localPlayer + kActSpeed, 0.0f);
        Memory::WriteFloat32(g.localPlayer + kActSpeed + 4, -3.0f);
    }
    {   // "poundclock": as "jumpclock", then down in the air: two test games on one PC ground-pound in the same instant
        static bool armed = false;
        static long long last = 0;
        static uint32_t downAt = 0;
        for (const auto& step : g.script) {
            if (step.entry == g.entries && step.frame == g.entryFrames && step.action == "poundclock") { armed = true; last = WallMs() / 8000; }
        }
        if (armed && WallMs() / 8000 != last) {
            armed = false;
            g.holdButtons = kWpadTwo;
            g.holdFrom = g.seq;
            g.holdUntil = g.seq + 16;
            downAt = g.seq + 22;
            OLOG("online: test: poundclock: we jump (t=%lld)\n", WallMs());
        }
        if (downAt != 0 && g.seq == downAt) {
            downAt = 0;
            g.holdButtons = kWpadLeft;   // sideways: screen down
            g.holdFrom = g.seq;
            g.holdUntil = g.seq + 20;
        }
    }
    {   // "jumpclock": armed, we jump as the PC's clock passes a whole 8 seconds: two test games on one PC jump in the same
        // instant, and both are at a block before either hears of the other.
        static bool armed = false;
        static long long last = 0;
        static uint32_t after = 0;   // "jumpclockN": N frames after it
        for (const auto& step : g.script) {
            if (step.entry == g.entries && step.frame == g.entryFrames && step.action.rfind("jumpclock", 0) == 0) {
                armed = true;
                last = WallMs() / 8000;
                after = static_cast<uint32_t>(std::atoi(step.action.c_str() + 9));
            }
        }
        if (armed && WallMs() / 8000 != last) {
            armed = false;
            g.holdButtons = kWpadTwo;
            g.holdFrom = g.seq + after;
            g.holdUntil = g.holdFrom + 20;
            OLOG("online: test: jumpclock: we jump (t=%lld)\n", WallMs());
        }
    }
    for (const auto& step : g.script) {
        if (step.entry != g.entries || step.frame != g.entryFrames || !InRam(g.localPlayer)) continue;
        const float x = RdF(g.localPlayer + kActPos), y = RdF(g.localPlayer + kActPos + 4);
        g.lastStepFrame = g.courseFrames;
        if (step.action == "goto") {
            uint32_t best = 0;
            for (const Puppet& p : g.puppets) {
                if (p.actor != 0 && p.shown && (best == 0 || RdF(p.actor + kActPos) > RdF(best + kActPos))) best = p.actor;
            }
            if (best == 0) {
                OLOG("online: test: goto, but nobody else here\n");
                continue;
            }
            const float tx = RdF(best + kActPos) - 24.0f, ty = RdF(best + kActPos + 4) + 16.0f;
            OLOG("online: test: goto from %.0f,%.0f to %.0f,%.0f (t=%lld)\n", x, y, tx, ty, WallMs());
            Teleport(tx, ty);
            g.glideHoldFor = 180;
        } else if (step.action.rfind("put", 0) == 0) {   // putX_Y: glide straight to course position X,Y (not up and over as toX_Y)
            float tx = 0.0f, ty = 0.0f;
            if (std::sscanf(step.action.c_str() + 3, "%f_%f", &tx, &ty) == 2) {
                OLOG("online: test: put at %.0f,%.0f (t=%lld)\n", tx, ty, WallMs());
                g.glidePos[0] = x;   // (straight there, not up and over: Teleport's way down goes through what is above)
                g.glidePos[1] = y;
                g.glidePath = {{tx, ty}};
                g.gliding = true;
                g.glideHoldFor = 0;
            }
        } else if (step.action == "onhead" || step.action == "pound") {
            // Drop onto the other player's head (ground-pounding on the way down for "pound").
            uint32_t other = 0;
            for (const Puppet& p : g.puppets) {
                if (p.actor != 0 && p.shown) other = p.actor;
            }
            if (other == 0) {
                OLOG("online: test: %s, but nobody else here\n", step.action.c_str());
                continue;
            }
            const float tx = RdF(other + kActPos), ty = RdF(other + kActPos + 4) + 72.0f;
            OLOG("online: test: %s: over the other player at %.0f,%.0f (t=%lld)\n", step.action.c_str(), tx,
                 RdF(other + kActPos + 4), WallMs());
            Teleport(tx, ty);
            g.glideHoldFor = 0;
            if (step.action == "pound") {
                const uint32_t frames = static_cast<uint32_t>(std::fabs(tx - x) + std::fabs(ty - y) + 320.0f) / 10 + 4;
                g.holdButtons = kWpadLeft;   // sideways: screen down
                g.holdFrom = g.seq + frames;
                g.holdUntil = g.holdFrom + 20;
            }
        } else if (step.action.rfind("item", 0) == 0) {   // itemXXXXXXXX: an item (settings, hex) out over us
            GuestCall call;
            const uint32_t pos = call.Scratch(0), ang = call.Scratch(16);
            Memory::WriteFloat32(pos, x + 24.0f);
            Memory::WriteFloat32(pos + 4, y + 48.0f);
            Memory::WriteFloat32(pos + 8, RdF(g.localPlayer + kActPos + 8));
            Memory::Write16(ang, 0); Memory::Write16(ang + 2, 0); Memory::Write16(ang + 4, 0);
            call.c->gpr[3] = kProfileItem;
            call.c->gpr[4] = static_cast<uint32_t>(std::strtoul(step.action.c_str() + 4, nullptr, 16));
            call.c->gpr[5] = pos;
            call.c->gpr[6] = ang;
            call.c->gpr[7] = 0;
            const uint32_t actor = call.Run(kFnConstruct);
            OLOG("online: test: item %s -> %08X\n", step.action.c_str() + 4, actor);
        } else if (step.action.rfind("stomp", 0) == 0 || step.action.rfind("touch", 0) == 0) {
            // stompP: dropped onto the nearest actor of profile P; touchP: held on it
            const bool touch = step.action.rfind("touch", 0) == 0;
            g.stompLift = touch ? -8.0f : 28.0f;
            const uint16_t want = static_cast<uint16_t>(std::atoi(step.action.c_str() + 5));
            uint32_t target = 0;
            float best = 1e9f;
            for (const auto& [flag, a] : g.flagToActor) {
                if (!InRam(a) || Profile(a) != want) continue;
                const float d = std::fabs(RdF(a + kActPos) - x);
                if (d < best) { best = d; target = a; }
            }
            if (target != 0) {
                OLOG("online: test: stomp profile %u at %.0f,%.0f\n", want, RdF(target + kActPos), RdF(target + kActPos + 4));
                g.stompTarget = target;   // held right over it a moment, then dropped on it
                g.stompFrames = 10;
            } else {
                OLOG("online: test: no profile %u here\n", want);
            }
        } else if (step.action.rfind("up", 0) == 0) {   // upN: up held N frames (into a door)
            g.holdButtons = kWpadRight;   // the remote held sideways: its right is the screen's up
            g.holdFrom = g.seq;
            g.holdUntil = g.seq + static_cast<uint32_t>(std::atoi(step.action.c_str() + 2));
        } else if (step.action.rfind("right", 0) == 0 || step.action.rfind("left", 0) == 0 || step.action.rfind("run", 0) == 0) {
            // rightN / leftN: walk N frames; runN: run right N frames (run button held: carrying on)
            const bool run = step.action[0] == 'u' || step.action.rfind("run", 0) == 0;
            const bool right = run || step.action[0] == 'r';
            g.holdButtons = (right ? kScrRight : kScrLeft) | (run ? kWpadOne : 0);
            g.holdFrom = g.seq;
            g.holdUntil = g.seq + static_cast<uint32_t>(std::atoi(step.action.c_str() + (run ? 3 : right ? 5 : 4)));
        } else if (step.action.rfind("power", 0) == 0) {   // powerN: power-up N (1 mushroom, 2 fire flower...)
            GameplayOptions::GivePowerUp(std::atoi(step.action.c_str() + 5));
        } else if (step.action == "shoot") {   // the run button tapped: a fireball with the fire flower
            g.holdButtons = kWpadOne;
            g.holdFrom = g.seq;
            g.holdUntil = g.seq + 6;
        } else if (step.action == "spin") {   // the remote shaken here, run button held 2.5 s (lift a player next to us)
            g.shakeUntil = g.seq + 12;
            g.holdButtons = kWpadOne;
            g.holdFrom = g.seq;
            g.holdUntil = g.seq + 150;
        } else if (step.action == "tongue") {   // the run button tapped where we are
            if (g.traceProfile == 5) g.tongueDiffAt = g.courseFrames + 7;
            if (const uint32_t y = RideYoshi(g.localPlayer); g.traceProfile == 5 && InRam(y)) g.tongueOwnAt = g.courseFrames + 7;
            g.holdButtons = kWpadOne;
            g.holdFrom = g.seq;
            g.holdUntil = g.seq + 8;
        } else if (step.action == "yoshi" || step.action == "egg") {
            // yoshi: a Yoshi out a little behind us (as from an egg: shared); egg: a Yoshi egg out a bit ahead,
            // as a block lets it out
            const bool egg = step.action == "egg";
            GuestCall call;
            const uint32_t pos = call.Scratch(0), ang = call.Scratch(16);
            Memory::WriteFloat32(pos, egg ? x + 48.0f : x - 80.0f);
            Memory::WriteFloat32(pos + 4, egg ? y + 48.0f : y + 8.0f);
            Memory::WriteFloat32(pos + 8, RdF(g.localPlayer + kActPos + 8));
            Memory::Write16(ang, 0); Memory::Write16(ang + 2, 0); Memory::Write16(ang + 4, 0);
            call.c->gpr[3] = egg ? kProfileYoshiEgg : kProfileYoshi;
            call.c->gpr[4] = 0;
            call.c->gpr[5] = pos;
            call.c->gpr[6] = ang;
            call.c->gpr[7] = 0;
            const uint32_t made = call.Run(kFnConstruct);
            OLOG("online: test: %s -> %08X\n", step.action.c_str(), made);
        } else if (step.action == "infront") {   // glide to just in front of the other player (its tongue's reach)
            for (const Puppet& p : g.puppets) {
                if (p.actor == 0 || !p.shown) continue;
                const float ox = RdF(p.actor + kActPos), oy = RdF(p.actor + kActPos + 4);
                const float tx = ox + (Memory::Read8(p.actor + kActDirection) == 0 ? 96.0f : -96.0f);
                OLOG("online: test: in front of the player at %.0f,%.0f: to %.0f\n", ox, oy, tx);
                Teleport(tx, oy + 4.0f);
                g.glideHoldFor = 30;
                break;
            }
        } else if (step.action == "shake") {   // the remote shaken, nothing held (a spin jump; off a Yoshi)
            g.shakeUntil = g.seq + 12;
        } else if (step.action == "dismount") {   // off our Yoshi
            const uint32_t ridden = RideYoshi(g.localPlayer);
            OLOG("online: test: dismount (Yoshi %08X)\n", ridden);
            if (InRam(ridden)) {
                GuestCall off;
                off.c->gpr[3] = ridden;
                off.Run(kFnYoshiRideOff);
            }
        } else if (step.action == "mount") {   // dropped onto the nearest Yoshi nobody rides
            uint32_t yoshi = 0;
            float best = 1e9f;
            for (const auto& [k, a] : g.yoshis) {
                if (!InRam(a)) continue;
                auto rs = g.yoshiRemoteSeq.find(k);
                if (rs != g.yoshiRemoteSeq.end() && g.seq - rs->second < 30) continue;   // ridden there
                const float d = std::fabs(RdF(a + kActPos) - x) + std::fabs(RdF(a + kActPos + 4) - y);
                if (d < best) { best = d; yoshi = a; }
            }
            if (yoshi != 0) {
                OLOG("online: test: mount Yoshi at %.0f,%.0f\n", RdF(yoshi + kActPos), RdF(yoshi + kActPos + 4));
                Teleport(RdF(yoshi + kActPos), RdF(yoshi + kActPos + 4) + 56.0f);
                g.glideHoldFor = 0;
            }
        } else if (step.action == "lick" || step.action.rfind("grab", 0) == 0) {   // "grabN": held N frames longer
            // Next to the other player, facing them; then "lick": the run button tapped (Yoshi's tongue),
            // "grab": held 2.5 s (pick them up), then let go.
            uint32_t other = 0;
            for (const Puppet& p : g.puppets) if (p.actor != 0 && p.shown) other = p.actor;
            if (other != 0) {
                const float ox = RdF(other + kActPos), oy = RdF(other + kActPos + 4);
                const float side = step.action == "lick" ? 56.0f : 14.0f;
                OLOG("online: test: %s player at %.0f,%.0f\n", step.action.c_str(), ox, oy);
                Teleport(ox - side, oy + 4.0f);
                g.glideHoldFor = 0;
                const uint32_t frames = static_cast<uint32_t>(std::fabs(ox - side - x) + std::fabs(oy - y) + 320.0f) / 10 + 12;
                g.holdButtons = step.action == "lick" ? kWpadOne : (kWpadOne | kScrRight);
                g.holdFrom = g.seq + frames;
                g.holdUntil = g.holdFrom + (step.action == "lick" ? 8 : 150);
                if (step.action != "lick") {   // a spin next to them (lifted), once there and standing
                    g.grabExtra = static_cast<uint32_t>(std::atoi(step.action.c_str() + 4));
                    g.holdFrom = g.holdUntil = 0;
                    g.grabWait = other;
                }
            }
        } else if (step.action.rfind("p2", 0) == 0 && g.coop) {
            // Testing, couch co-op: "p2near" puts player 2 right next to us; "p2<buttons>N" holds them N frames
            // on remote 2 (buttons: r right, l left, j jump (2), u run (1), d down)
            const uint32_t p2 = GetPlayer(1);
            const std::string what = step.action.substr(2);
            const auto coopYoshis = [&](std::vector<uint32_t>& out) {
                int left = 600;
                for (uint32_t a = 0; left-- > 0;) {
                    GuestCall next;
                    next.c->gpr[3] = 2;
                    next.c->gpr[4] = a;
                    a = next.Run(0x80162DB0u);
                    if (!InRam(a)) break;
                    if (Profile(a) == kProfileYoshi) out.push_back(a);
                }
            };
            // A couch player put somewhere: on a Yoshi, the Yoshi goes there (its rider sits on it).
            const auto place = [&](uint32_t who, float px, float py) {
                uint32_t body = who;
                if ((Memory::Read32(who + kPyStatus + 8) & kRideYoshiBit) != 0) {
                    std::vector<uint32_t> ys;
                    coopYoshis(ys);
                    for (uint32_t a : ys) if (Memory::Read32(a + kYoshiRider) == Memory::Read32(who)) body = a;
                }
                Memory::WriteFloat32(body + kActPos, px);
                Memory::WriteFloat32(body + kActPos + 4, py);
                Memory::WriteFloat32(body + kActSpeed, 0.0f);
                Memory::WriteFloat32(body + kActSpeed + 4, 0.0f);
                if (body != who) { Memory::WriteFloat32(who + kActPos, px); Memory::WriteFloat32(who + kActPos + 4, py + 8.0f); }
            };
            const auto at = [&](uint32_t who, int axis) {   // where a couch player is (its Yoshi, when riding)
                uint32_t body = who;
                if ((Memory::Read32(who + kPyStatus + 8) & kRideYoshiBit) != 0) {
                    std::vector<uint32_t> ys;
                    coopYoshis(ys);
                    for (uint32_t a : ys) if (Memory::Read32(a + kYoshiRider) == Memory::Read32(who)) body = a;
                }
                return RdF(body + kActPos + 4 * axis);
            };
            if (what == "yoshi" && InRam(p2)) {   // a Yoshi out a little behind player 2
                GuestCall call;
                const uint32_t pos = call.Scratch(0), ang = call.Scratch(16);
                Memory::WriteFloat32(pos, RdF(p2 + kActPos) - 80.0f);
                Memory::WriteFloat32(pos + 4, RdF(p2 + kActPos + 4) + 8.0f);
                Memory::WriteFloat32(pos + 8, RdF(p2 + kActPos + 8));
                Memory::Write16(ang, 0); Memory::Write16(ang + 2, 0); Memory::Write16(ang + 4, 0);
                call.c->gpr[3] = kProfileYoshi;
                call.c->gpr[4] = 0;
                call.c->gpr[5] = pos;
                call.c->gpr[6] = ang;
                call.c->gpr[7] = 0;
                OLOG("online: test: p2yoshi -> %08X\n", call.Run(kFnConstruct));
            } else if ((what == "mount" || what == "p1mount") && InRam(p2)) {   // onto the nearest Yoshi nobody rides (p2p1mount: player 1)
                const uint32_t who = what == "mount" ? p2 : g.localPlayer;
                std::vector<uint32_t> ys;
                coopYoshis(ys);
                uint32_t yoshi = 0;
                float best = 1e9f;
                for (uint32_t a : ys) {
                    if (Memory::Read32(a + kYoshiRider) != 0) continue;
                    const float d = std::fabs(RdF(a + kActPos) - RdF(who + kActPos)) + std::fabs(RdF(a + kActPos + 4) - RdF(who + kActPos + 4));
                    if (d < best) { best = d; yoshi = a; }
                }
                if (yoshi != 0) {
                    Memory::WriteFloat32(who + kActPos, RdF(yoshi + kActPos));
                    Memory::WriteFloat32(who + kActPos + 4, RdF(yoshi + kActPos + 4) + 56.0f);
                    Memory::WriteFloat32(who + kActSpeed, 0.0f);
                    Memory::WriteFloat32(who + kActSpeed + 4, 0.0f);
                }
                OLOG("online: test: %s: Yoshi %08X of %zu\n", step.action.c_str(), yoshi, ys.size());
            } else if (what == "shake") {
                g.coopShakeUntil = g.seq + 12;
            } else if (what == "under" && InRam(p2)) {   // player 1 put over player 2 (lands on them)
                place(g.localPlayer, at(p2, 0), at(p2, 1) + 80.0f);
            } else if (what.rfind("put", 0) == 0 && InRam(p2)) {   // p2putX_Y
                float px = 0, py = 0;
                if (std::sscanf(what.c_str() + 3, "%f_%f", &px, &py) == 2) place(p2, px, py);
            } else if ((what.rfind("near", 0) == 0 || what == "above") && InRam(p2)) {   // "nearN": N px to our side
                const float dx = what == "above" ? 0.0f : (what.size() > 4 ? static_cast<float>(std::atof(what.c_str() + 4)) : 14.0f);
                const float dy = what == "above" ? 80.0f : 4.0f;
                const float bx = at(g.localPlayer, 0), by = at(g.localPlayer, 1);
                place(p2, bx + dx, by + dy);
                OLOG("online: test: player 2 to %.0f,%.0f\n", bx + dx, by + dy);
            } else {
                uint32_t bits = 0;
                size_t i = 0;
                for (; i < what.size() && !std::isdigit(static_cast<unsigned char>(what[i])); ++i) {
                    switch (what[i]) {
                    case 'r': bits |= kScrRight; break;
                    case 'l': bits |= kScrLeft; break;
                    case 'j': bits |= kWpadTwo; break;
                    case 'u': bits |= kWpadOne; break;
                    case 'd': bits |= kWpadLeft; break;   // sideways remote: screen down
                    default: break;
                    }
                }
                g.coopHold = bits;
                g.coopFrom = g.seq;
                g.coopUntil = g.seq + static_cast<uint32_t>(std::atoi(what.c_str() + i));
                OLOG("online: test: player 2 holds %08X for %s frames\n", bits, what.c_str() + i);
            }
        } else if (step.action.rfind("jumpclock", 0) == 0 || step.action == "poundclock") {   // (above)
        } else if (step.action.rfind("btn", 0) == 0) {   // btn<rludjb>N: those buttons held N frames (j jump, b run / tongue)
            uint32_t buttons = 0;
            size_t i = 3;
            for (; i < step.action.size() && !std::isdigit(static_cast<unsigned char>(step.action[i])); ++i) {
                switch (step.action[i]) {
                case 'r': buttons |= kScrRight; break;
                case 'l': buttons |= kScrLeft; break;
                case 'u': buttons |= kWpadRight; break;   // sideways: screen up
                case 'd': buttons |= kWpadLeft; break;
                case 'j': buttons |= kWpadTwo; break;
                case 'b': buttons |= kWpadOne; break;
                default: break;
                }
            }
            g.holdButtons = buttons;
            g.holdFrom = g.seq;
            g.holdUntil = g.seq + static_cast<uint32_t>(std::atoi(step.action.c_str() + i));
        } else if (step.action.rfind("jump", 0) == 0) {   // jumpN: jump held N frames (on a Yoshi: a flutter)
            g.holdButtons = kWpadTwo;
            g.holdFrom = g.seq;
            g.holdUntil = g.seq + static_cast<uint32_t>(std::atoi(step.action.c_str() + 4));
        } else if (step.action == "down") {   // hold down 1.5 s (into a pipe under us)
            OLOG("online: test: down at %.0f,%.0f\n", x, y);
            g.holdButtons = kWpadLeft;   // sideways: screen down
            g.holdFrom = g.seq;
            g.holdUntil = g.seq + 90;
        } else if (step.action == "star") {   // testing: a star for our player, 10 s
            GuestCall star;
            star.c->gpr[3] = g.localPlayer;
            star.c->gpr[4] = 0;
            star.c->gpr[5] = 600;
            star.Run(0x80145B50u);
            OLOG("online: test: a star for our player\n");
        } else if (step.action == "up") {   // hold up and jump 1.5 s (into a pipe over us)
            OLOG("online: test: up at %.0f,%.0f\n", x, y);
            g.holdButtons = kWpadRight | kWpadTwo;   // sideways: screen up
            g.holdFrom = g.seq;
            g.holdUntil = g.seq + 90;
        } else if (step.action == "tostar") {   // testing: glide onto the nearest star coin
            uint32_t best = 0;
            float bd = 1e30f;
            std::map<int, int> types;
            for (const auto& [flag, actor] : g.flagToActor) {
                if (!InRam(actor) || Memory::Read32(actor + kActSpawnFlag) != flag) continue;
                const uint16_t type = static_cast<uint16_t>(g.flagToKey[flag] >> 32);
                ++types[type];
                if (type != kSpriteStarCoin) continue;
                const float d = std::fabs(RdF(actor + kActPos) - x) + std::fabs(RdF(actor + kActPos + 4) - y);
                if (d < bd) { bd = d; best = actor; }
            }
            if (best != 0) {
                OLOG("online: test: to star coin %08X (profile %u, settings %08X) at %.0f,%.0f\n", best, Profile(best),
                     Memory::Read32(best + 4), RdF(best + kActPos), RdF(best + kActPos + 4));
                Teleport(RdF(best + kActPos), RdF(best + kActPos + 4));
                g.glideHoldFor = 60;
            } else {
                std::string seen;
                for (const auto& [t, n] : types) seen += std::to_string(t) + "x" + std::to_string(n) + " ";
                OLOG("online: test: no star coin here; sprite types: %s\n", seen.c_str());
                Teleport(x + 500.0f, y - 48.0f);   // on along the course, to look again
                g.glideHoldFor = 60;
            }
        } else if (step.action.rfind("to", 0) == 0) {   // toX,Y: glide there (course coordinates)
            float tx = 0, ty = 0;
            std::string at = step.action.substr(2);
            std::replace(at.begin(), at.end(), '_', ',');   // to1784_-380 (a comma splits PowerShell arguments)
            if (std::sscanf(at.c_str(), "%f,%f", &tx, &ty) == 2) {
                OLOG("online: test: to %.0f,%.0f from %.0f,%.0f\n", tx, ty, x, y);
                Teleport(tx, ty);
                g.glideHoldFor = 60;
            }
        } else if (step.action == "hang") {   // testing the hang watchdog: this game stops here for good
            OLOG("online: test: hanging on purpose\n");
            for (volatile uint32_t spin = 0;; spin = spin + 1) {}
        } else if (step.action == "press") {   // the big switch that shows, ground-pounded
            uint32_t at = 0;
            for (const auto& [flag, actor] : g.flagToActor) {
                if (!InRam(actor) || Memory::Read32(actor + kActSpawnFlag) != flag || Profile(actor) != 72) continue;
                const std::string state = StateName(EnemyState(actor));
                OLOG("online: test: switch %012llX id %X shown %u %s\n", static_cast<unsigned long long>(g.flagToKey[flag]), Memory::Read32(actor),
                     Memory::Read8(actor + 292), state.c_str());
                if (Memory::Read8(actor + 292) != 0 && state.find("_Wait") != std::string::npos) at = actor;
            }
            OLOG("online: test: press %s\n", at != 0 ? "it" : "NONE SHOWS");
            if (at != 0) {
                const float tx = RdF(at + kActPos), ty = RdF(at + kActPos + 4) + 96.0f;
                Teleport(tx, ty);
                g.glideHoldFor = 0;
                g.holdButtons = kWpadLeft;   // sideways: screen down
                g.holdFrom = g.seq + static_cast<uint32_t>(std::fabs(tx - x) + std::fabs(ty - y) + 320.0f) / 10 + 4;
                g.holdUntil = g.holdFrom + 20;
            }
        } else if (step.action.rfind("midway", 0) == 0) {   // midwayA.E: the midway flag of area A+1 with entrance E, taken by us
            const uint32_t info = Memory::Read32(kInfoInstance), stage = Memory::Read32(kStageInstance);
            if (InRam(info) && InRam(stage) && step.action.size() >= 9) {
                const uint8_t was = Memory::Read8(stage + 0x120E);
                Memory::Write8(stage + 0x120E, static_cast<uint8_t>(step.action[6] - '0'));
                GuestCall flag;
                flag.c->gpr[3] = info + 8;
                flag.c->gpr[4] = 1;
                flag.c->gpr[5] = static_cast<uint32_t>(std::atoi(step.action.c_str() + 8));
                flag.c->gpr[6] = 0;
                flag.c->gpr[7] = 0;
                flag.Run(0x8008EF30u);
                Memory::Write8(stage + 0x120E, was);
                OLOG("online: test: %s taken, its place %.0f,%.0f\n", step.action.c_str(), RdF(info + 16), RdF(info + 20));
            }
        } else if (step.action == "pit") {
            OLOG("online: test: into the pit from %.0f,%.0f (t=%lld)\n", x, y, WallMs());
            g.glidePos[0] = x;
            g.glidePos[1] = y;
            g.glidePath = {{x, y - 600.0f}};
            g.gliding = true;
            g.glideHoldFor = 0;
        }
    }
    (void)view;
}

// Testing: a player in a clown car, flown to a third in from the left, in the middle of the screen; shoot: a shot every 2 s.
uint32_t FlyCar(uint32_t player, int number, bool shoot) {
    const uint32_t bg = Memory::Read32(kBgParameter);
    if (!InRam(bg) || !InRam(player)) return 0;
    const float x = (RdF(player + kActPos) - RdF(bg + 0x38)) / RdF(bg + 0x40);
    const float y = (RdF(bg + 0x3C) - RdF(player + kActPos + 4)) / RdF(bg + 0x44);
    // 12: where Bowser's rocks come down (couch co-op: only player 2 goes there); 13: all to one spot, against each
    // other; 14: after the item bubbles.
    float wantX = g.autopilot == 12 && (!g.coop || number == 1) ? 0.56f : number == 0 ? 0.25f : 0.45f, wantY = 0.40f;
    if (g.autopilot == 13) wantX = 0.35f;
    if (g.autopilot == 16) wantX = number != 0 ? 0.45f : g.courseFrames % 300 < 150 ? 0.15f : 0.75f;   // flies through the other, over and over
    if (g.autopilot == 14) {
        float best = 1e9f;
        for (const auto& [flag, a] : g.flagToActor) {
            if (!InRam(a) || Memory::Read32(a + kActSpawnFlag) != flag || Profile(a) != 221) continue;
            const float bx = (RdF(a + kActPos) - RdF(bg + 0x38)) / RdF(bg + 0x40), by = (RdF(bg + 0x3C) - RdF(a + kActPos + 4)) / RdF(bg + 0x44);
            const float d = std::hypot(bx - x, by - y);
            if (bx < 0.05f || bx > 0.95f || by < 0.1f || by > 0.9f || d > best) continue;
            best = d;
            wantX = bx;
            wantY = by;
        }
        for (const auto& [key, item] : g.netItems) {   // (what came out of one first)
            if (item.profile != kProfileItem || !InRam(item.actor)) continue;
            wantX = std::clamp((RdF(item.actor + kActPos) - RdF(bg + 0x38)) / RdF(bg + 0x40), 0.05f, 0.95f);
            wantY = std::clamp((RdF(bg + 0x3C) - RdF(item.actor + kActPos + 4)) / RdF(bg + 0x44), 0.1f, 0.9f);
        }
    }
    const uint32_t shot = shoot && (g.courseFrames + 60 * number) % 120 < 4 ? kWpadTwo : 0;
    return shot | (x < wantX - 0.04f ? kScrRight : x > wantX + 0.04f ? kScrLeft : 0) | (y > wantY + 0.05f ? kWpadRight : y < wantY - 0.05f ? kWpadLeft : 0);   // (up, down: held sideways)
}

// ---- autopilot (testing): menus by pressing 2, then a little run in the course ----
#ifndef NSMBW_NEWER_CODE
int PlainMapWalkTest() {
    static const int v = std::getenv("NSMBW_MAPWALK") != nullptr ? std::atoi(std::getenv("NSMBW_MAPWALK")) : 0;
    return v;
}
#endif
uint32_t AutopilotButtons() {
    if (g.autopilot == 0) return 0;
    const uint16_t scene = Memory::Read16(kNowScene);
    const uint32_t f = g.seq;
    if (g.grabWait != 0 && g.inCourse && !g.gliding && InRam(g.localPlayer)) {
        const uint32_t me = g.localPlayer;
        const float dx = std::fabs(RdF(me + kActPos) - RdF(g.grabWait + kActPos));
        const float dy = std::fabs(RdF(me + kActPos + 4) - RdF(g.grabWait + kActPos + 4));
        if (dx < 28.0f && dy < 6.0f && std::fabs(RdF(me + kActSpeed + 4)) < 0.01f) {
            OLOG("online: test: next to them (%.0f px): spin\n", dx);
            g.grabWait = 0;
            g.holdButtons = kWpadOne;
            g.holdFrom = f + 2;
            g.holdUntil = f + 152 + g.grabExtra;
            g.shakeUntil = f + 14;
        }
    }
    if (g.inCourse && g.holdButtons != 0 && f >= g.holdFrom && f < g.holdUntil) return g.holdButtons;
    if (g.inCourse) {
        switch (g.autopilot) {
        case 1:   // run right, jumping now and then
            return kScrRight | kWpadOne | ((f % 90) < 20 ? kWpadTwo : 0);
        case 10: case 11: case 12: case 13: case 14: case 15: case 16:   // the clown car: into it, then flown (FlyCar); 15: steered past it first
            return OurCarSeat() == 0 ? (g.autopilot == 15 ? kScrRight : 0) : FlyCar(g.localPlayer, g.localSlot, g.autopilot == 11 || g.autopilot >= 13);
        case 2:   // stay, hop
            return (f % 120) < 10 ? kWpadTwo : 0;
        case 3:   // walk right for a while, then back left
            return ((f / 240) % 2 == 0 ? kScrRight : kScrLeft) | ((f % 70) < 15 ? kWpadTwo : 0);
        case 4:   // fire flower once in, then stand (testing how the others look)
            if (g.courseFrames == 240) GameplayOptions::GivePowerUp(2);
            return 0;
        case 5:   // fire flower (again whenever lost), run right shooting fireballs, jumping now and then
            if (g.courseFrames > 60 && g.courseFrames % 120 == 61 && InRam(g.localPlayer) &&
                Memory::Read32(g.localPlayer + kPyPowerup) != 2) {
                GameplayOptions::GivePowerUp(2);
            }
            return kScrRight | ((f % 16) < 6 ? kWpadOne : 0) | ((f % 100) < 22 ? kWpadTwo : 0);
        case 9:   // played by hand (FilterInput lets the controller through)
        case 6:   // stand still (the test script moves it)
            return 0;
        case 7:   // fire flower, stand facing right, a fireball now and then
            if (g.courseFrames > 60 && g.courseFrames % 120 == 61 && InRam(g.localPlayer) &&
                Memory::Read32(g.localPlayer + kPyPowerup) != 2) {
                GameplayOptions::GivePowerUp(2);
            }
            return (f % 45) < 4 ? kWpadOne : 0;
        default:
            return 0;
        }
    }
    // The world map (or on the way to it) is the room's: its START takes it from here. A press there
    // would enter whatever course Mario stands on.
    const uint32_t word = Memory::Read32(kSceneWord);
#ifndef NSMBW_NEWER_CODE
    // (testing the plain map: NSMBW_MAPWALK=1 walks right, waits, walks back left; =2 stays put)
    if (scene == kSceneWorldMap && PlainMapWalkTest() == 1) {
        const uint32_t t = f % 900;
        return t >= 300 && t < 330 ? kScrRight : t >= 700 && t < 730 ? kScrLeft : 0;
    }
#endif
    if (scene == kSceneWorldMap || (word >> 16) == kSceneWorldMap || (word >> 16) == kSceneCourseIn) return 0;
    // File select: always save File 1 (the cursor starts on the file last played).
    if (GameMenus::FileSelectWaiting()) {
        const int cursor = GameMenus::FileSelectCursor();
        return (f % 20) < 4 ? (cursor == 0 ? kWpadTwo : kScrLeft) : 0;
    }
    return (f % 20) < 4 ? kWpadTwo : 0;      // title, player count, story text
}

} // namespace

// ---- hooks ----

// Puppets never run the player's own physics, states or collision with the course: they are posed.
extern "C" void Online_PlBaseExecute(CpuContext* ctx) {
    const int index = PuppetIndex(ctx->gpr[3]);
    if (index < 0 && g.active && g.inCourse && !g.yoshiKeys.empty()) {
        auto yk = g.yoshiKeys.find(ctx->gpr[3]);
        if (yk != g.yoshiKeys.end() && ctx->gpr[3] != RideYoshi(g.localPlayer)) {
            const uint64_t key = yk->second;
            if (RiddenElsewhere(key)) {   // posed entirely: its own moves would fight its rider's
                if (YoshiHatching(ctx->gpr[3])) {   // not out yet here: out now, or it would go on with that later
                    const uint32_t change = Memory::Read32(Memory::Read32(ctx->gpr[3] + 0x60) + 660);
                    if (InMem(change)) {
                        GuestCall out;
                        out.c->gpr[3] = ctx->gpr[3];
                        out.c->gpr[4] = kYoshiStateAloneWait;
                        out.c->gpr[5] = 0;
                        out.Run(change);
                    }
                }
                SeatUnderRider(ctx->gpr[3]);
                PoseYoshi(ctx->gpr[3], g.yoshiRemote[key]);
                RiddenYoshiBox(ctx->gpr[3]);
                ctx->gpr[3] = 1;
                return;
            }
            if (AnimatedElsewhere(key)) {   // alone: it runs here (touchable, mountable), animated as there
                // Where it is, and which way it faces, is the other game's (FollowYoshi set that just now):
                // its own moves here (falling, keeping to this screen's edges) are undone.
                const uint32_t yoshi = ctx->gpr[3];
                const float px = RdF(yoshi + kActPos), py = RdF(yoshi + kActPos + 4);
                const uint8_t dir = Memory::Read8(yoshi + kActDirection);
                const uint16_t ang = Memory::Read16(yoshi + kActAngle + 2);
                func_80046BB0(ctx);
                const uint32_t ret = ctx->gpr[3];
                Memory::WriteFloat32(yoshi + kActPos, px);
                Memory::WriteFloat32(yoshi + kActPos + 4, py);
                Memory::Write8(yoshi + kActDirection, dir);
                Memory::Write16(yoshi + kActAngle + 2, ang);
                // (Coming out: that is played here to its end, which it waits for.)
                if (!YoshiHatching(yoshi)) PoseYoshi(yoshi, g.yoshiRemote[key]);
                ctx->gpr[3] = ret;
                return;
            }
        }
    }
    if (index < 0) {
        const bool ours = g.active && g.inCourse && ctx->gpr[3] == g.localPlayer;
        func_80046BB0(ctx);
        if (ours && g.carriedPuppet > 0) {   // moved: the player we hold goes with us this same frame
            const uint32_t ret = ctx->gpr[3];
            HoldCarried();
            ctx->gpr[3] = ret;
        }
        return;
    }
    PosePuppet(index, ctx->gpr[3]);
    if (g.puppets[index].shown && !g.tearingDown) {
        OnlineClient::View view;
        OnlineClient::GetView(view);
        const int slot = ServerSlotOfPuppet(index);
        if (slot >= 0 && view.peers[slot].samples > 0) StandOnPlatform(index, ctx->gpr[3], view.peers[slot].recent[0].state);
    } else {
        g.standOn[index] = {};
    }
    PlaceHeldBy(index);
    UnseatPuppet(ctx->gpr[3]);
    ctx->gpr[3] = 1;
}
REGISTER_NATIVE_FUNCTION_AS(0x80046BB0, Online_PlBaseExecute, "Online_PlBaseExecute_80046bb0");

// dGameCom::setGameStop (every frame, dLastActor_c::execute): what stops the course this frame, bit 1
// the pause menu. Online, pausing stops nothing: the course (its enemies, the timer, the others, this
// player too) goes on, as it does in the other games; only this player's buttons go to the menu (see
// Online_PyKeyUpdate).
extern "C" void func_800B3A30(CpuContext* ctx);
extern "C" void Online_SetGameStop(CpuContext* ctx) {
    func_800B3A30(ctx);
    const bool was = g.pausedOnline;
    g.pausedOnline = false;
    if (!g.active || !g.inCourse || g.coop) return;
    const uint32_t stop = Memory::Read32(kGameStop);
    if ((stop & 1u) != 0) {
        Memory::Write32(kGameStop, stop & ~1u);
        g.pausedOnline = true;
        if (!was) OLOG("online: paused: the course goes on, our player too (its buttons are the menu's)\n");
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x800B3A30, Online_SetGameStop, "Online_SetGameStop_800b3a30");

// dAcPyKey_c::update: the player's buttons this frame. Paused online, the player goes on but presses
// nothing (the buttons work the pause menu): cleared as dAcPyKey_c::clearAllKey does.
extern "C" void func_8005E040(CpuContext* ctx);
extern "C" void Online_PyKeyUpdate(CpuContext* ctx) {
    const uint32_t key = ctx->gpr[3];
    func_8005E040(ctx);
    if (g.active && g.inCourse && g.pausedOnline && InRam(g.localPlayer) && key > g.localPlayer &&
        key < g.localPlayer + 0x4000) {
        Memory::Write16(key + 4, 0);
        Memory::Write16(key + 6, 0);
        Memory::Write16(key + 12, 0);
        Memory::Write16(key + 14, 0);
        Memory::Write8(key + 23, 0);
        Memory::Write8(key + 24, 0);
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x8005E040, Online_PyKeyUpdate, "Online_PyKeyUpdate_8005e040");

// This player's sound effects, made on its own sound object: kept to send (see PlayPuppetSounds).
void KeepSound(CpuContext* ctx, bool hasArg) {
    if (!g.active || !g.inCourse || g.playingRemoteSound || !InRam(g.localPlayer)) return;
    const uint32_t obj = ctx->gpr[3];
    if (obj > g.localPlayer && obj < g.localPlayer + 0x4000) {
        g.sndOffset = obj - g.localPlayer;
    } else {
        // Riding a Yoshi: its jumps, flutters, tongue are made on the Yoshi's own (played on the stand-in).
        const uint32_t yoshi = g.yoshis.empty() ? 0 : RideYoshi(g.localPlayer);
        if (yoshi == 0 || obj <= yoshi || obj >= yoshi + 0x4000) return;   // not the player's own
    }
    if (ctx->gpr[4] == 0 || ctx->gpr[4] > 0xFFFF) return;
    for (int i = kStateSounds - 1; i > 0; --i) { g.sounds[i] = g.sounds[i - 1]; g.soundArgs[i] = g.soundArgs[i - 1]; }
    g.soundHasArg = static_cast<uint8_t>((g.soundHasArg << 1) & ((1u << kStateSounds) - 1));
    g.sounds[0] = static_cast<uint16_t>(ctx->gpr[4]);
    g.soundArgs[0] = hasArg ? static_cast<int16_t>(ctx->gpr[5]) : 0;
    if (hasArg) g.soundHasArg |= 1;
    ++g.soundCount;
}
extern "C" void Online_PlySound(CpuContext* ctx) { KeepSound(ctx, false); func_80057ED0(ctx); }
extern "C" void Online_PlySoundArg(CpuContext* ctx) { KeepSound(ctx, true); func_80057F50(ctx); }
REGISTER_NATIVE_FUNCTION_AS(0x80057ED0, Online_PlySound, "Online_PlySound_80057ed0");
REGISTER_NATIVE_FUNCTION_AS(0x80057F50, Online_PlySoundArg, "Online_PlySoundArg_80057f50");

// ---- the course's sounds (coins, bricks, enemies hit) ----
// They are made by whatever is hit or taken, only in the game where it happens; the others see it gone, in
// silence. So each is told to the others with its place, and played there when on their screen. Much of it
// happens in every game by itself though (an enemy's death is played again, a block bounces in each): a sound
// this game has just made at that place is not played twice, and one played for another is not made again.
extern "C" void func_80197F00(CpuContext* ctx);  // SndObjctCmnEmy::startSound(id, pos, remote)
extern "C" void func_80198290(CpuContext* ctx);  // SndObjctCmnEmy::startSound(id, pos, arg, remote)
extern "C" void func_80198C30(CpuContext* ctx);  // SndObjctCmnMap::startSound(id, pos, remote)
extern "C" void func_80198FC0(CpuContext* ctx);  // SndObjctCmnMap::startSound(id, pos, arg, remote)
extern "C" void func_80197650(CpuContext* ctx);  // SndObjctEmy::startSound(id, remote): an enemy's own
extern "C" void func_801978F0(CpuContext* ctx);  // SndObjctEmy::startSound(id, arg, remote)
namespace {
enum SoundKind : uint8_t { kSoundEnemies = 0, kSoundMap = 1, kSoundEnemyOwn = 2 };
constexpr int kSoundsPerEvent = 3;

// Enemies stand a little apart in the two games; coins and blocks do not (and lie side by side: 16 apart).
float SameSoundRange(uint8_t kind) { return kind == kSoundMap ? 10.0f : 48.0f; }

template <typename List>
bool MatchSound(List& list, uint32_t id, uint8_t kind, float x, float y, uint32_t within, int notSlot, bool mark) {
    for (auto& h : list) {
        if (h.matched || h.id != id || h.slot == notSlot || g.seq - h.at > within) continue;
        const float range = SameSoundRange(kind);
        if (std::fabs(h.x - x) > range || std::fabs(h.y - y) > range) continue;
        if (mark) h.matched = true;
        return true;
    }
    return false;
}

// The place a sound is made at, from the one on the screen the game gives it (dAudio::cvtSndObjctPos, back).
bool SoundPlace(uint32_t vec, float& x, float& y) {
    const uint32_t param = Memory::Read32(kBgParameter);
    if (!InRam(param) || !InRam(vec)) return false;
    const float w = RdF(param + 0x40), h = RdF(param + 0x44);
    x = RdF(param + 0x38) + w * 0.5f + RdF(vec) * w * 0.5f;
    y = RdF(param + 0x3C) - h * 0.5f + RdF(vec + 4) * h * 0.5f;
    return std::isfinite(x) && std::isfinite(y) && std::fabs(x) < 32000.0f && std::fabs(y) < 32000.0f;
}

// Before a sound of the course is made here. False: it was played for another player already.
bool WorldSound(uint32_t id, uint32_t vec, uint8_t kind, bool hasArg, int16_t arg) {
    if (g.aheadRun) return false;   // (a boss's intro run through unseen: unheard too)
    if (!g.active || !g.inCourse || g.coop || g.playingRemoteSound || g.tearingDown || id == 0 || id > 0xFFFF) return true;
    float x, y;
    if (!SoundPlace(vec, x, y)) return true;
    if (MatchSound(g.gotSounds, id, kind, x, y, 30, -2, true)) { ++g.sameSounds; return false; }
    g.ownSounds[g.ownSoundNext++ % 64] = {id, g.seq, x, y, kind, -1, false};
    if (g.applyingRemote || !InRam(g.localPlayer) || g.soundsOut.size() >= 12) return true;
    if (kind == kSoundEnemyOwn) {
        // What an enemy does by itself it does in every game: only one our player has just touched.
        bool ours = false;
        for (const auto& [actor, when] : g.localTouch) {
            if (g.seq - when > 60 || !InRam(actor)) continue;
            if (std::fabs(RdF(actor + kActPos) - x) < 48.0f && std::fabs(RdF(actor + kActPos + 4) - y) < 48.0f) { ours = true; break; }
        }
        if (!ours) return true;
    }
    g.soundsOut.push_back({static_cast<uint16_t>(id), arg, static_cast<int16_t>(x), static_cast<int16_t>(y), hasArg, kind});
    return true;
}

// Once a frame: this frame's sounds, a few to an event.
void SendWorldSounds() {
    if (g.soundsOut.empty()) return;
    if (g.active && g.inCourse) {
        for (size_t i = 0; i < g.soundsOut.size(); i += kSoundsPerEvent) {
            Event e;
            e.type = kEvShot;   // live only (the server passes it on as one)
            e.course = g.course;
            e.a = static_cast<uint32_t>(g.area) << 24;
            e.b = kSoundTag;    // low half: per sound 4 bits, 1 there, 2 has an argument, 4 the map's
            uint32_t* const at[kSoundsPerEvent][2] = {{&e.c, &e.d}, {&e.e, &e.f}, {&e.g, &e.h}};
            for (int k = 0; k < kSoundsPerEvent && i + k < g.soundsOut.size(); ++k) {
                const auto& o = g.soundsOut[i + k];
                e.b |= (1u | (o.hasArg ? 2u : 0u) | (o.kind == kSoundMap ? 4u : 0u)) << (4 * k);
                *at[k][0] = static_cast<uint32_t>(o.id) << 16 | static_cast<uint16_t>(o.arg);
                *at[k][1] = static_cast<uint32_t>(static_cast<uint16_t>(o.x)) << 16 | static_cast<uint16_t>(o.y);
                ++g.sentSounds;
            }
            OnlineClient::SendEvent(e);
        }
    }
    g.soundsOut.clear();
}

void ApplyWorldSounds(const Event& e) {
    if (!g.inCourse || g.coop || g.tearingDown || e.course != g.course || (e.a >> 24) != g.area || g.courseFrames < 30) return;
    const uint32_t words[kSoundsPerEvent][2] = {{e.c, e.d}, {e.e, e.f}, {e.g, e.h}};
    for (int k = 0; k < kSoundsPerEvent; ++k) {
        const uint32_t how = (e.b >> (4 * k)) & 0xF;
        if ((how & 1) == 0) continue;
        const uint32_t id = words[k][0] >> 16;
        const int16_t arg = static_cast<int16_t>(words[k][0] & 0xFFFF);
        const float x = static_cast<int16_t>(words[k][1] >> 16), y = static_cast<int16_t>(words[k][1] & 0xFFFF);
        const uint8_t kind = (how & 4) != 0 ? kSoundMap : kSoundEnemies;
        if (id == 0 || !NearScreen(x, y, 16.0f)) continue;
        if (MatchSound(g.ownSounds, id, kind, x, y, 40, -2, true) || MatchSound(g.gotSounds, id, kind, x, y, 30, e.slot, false)) {
            ++g.sameSounds;
            continue;
        }
        GuestCall call;
        const uint32_t obj = Memory::Read32(call.c->gpr[13] + (kind == kSoundMap ? kSdaSndMap : kSdaSndEmy));
        if (!InRam(obj)) continue;
        g.gotSounds[g.gotSoundNext++ % 64] = {id, g.seq, x, y, kind, static_cast<int8_t>(e.slot), false};
        const uint32_t place = call.Scratch(0), screen = call.Scratch(16);
        Memory::WriteFloat32(place, x);
        Memory::WriteFloat32(place + 4, y);
        Memory::WriteFloat32(place + 8, 0.0f);
        call.c->gpr[3] = screen;
        call.c->gpr[4] = place;
        call.Run(kFnCvtSndPos);
        call.c->gpr[3] = obj;
        call.c->gpr[4] = id;
        call.c->gpr[5] = screen;
        const bool hasArg = (how & 2) != 0;
        call.c->gpr[6] = hasArg ? static_cast<uint32_t>(static_cast<int32_t>(arg)) : 0;
        call.c->gpr[7] = 0;
        g.playingRemoteSound = true;
        call.Run(kind == kSoundMap ? (hasArg ? 0x80198FC0u : 0x80198C30u) : (hasArg ? 0x80198290u : 0x80197F00u));
        g.playingRemoteSound = false;
        if (g.playedSounds++ < 40) OLOG("online: heard player %d's sound %u at %.0f,%.0f\n", e.slot + 1, id, x, y);
    }
}
}  // namespace

extern "C" void Online_SndCmnEmy(CpuContext* ctx) {
    if (!WorldSound(ctx->gpr[4], ctx->gpr[5], kSoundEnemies, false, 0)) { ctx->gpr[3] = 0; return; }
    func_80197F00(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80197F00, Online_SndCmnEmy, "Online_SndCmnEmy_80197f00");
extern "C" void Online_SndCmnEmyArg(CpuContext* ctx) {
    if (!WorldSound(ctx->gpr[4], ctx->gpr[5], kSoundEnemies, true, static_cast<int16_t>(ctx->gpr[6]))) { ctx->gpr[3] = 0; return; }
    func_80198290(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80198290, Online_SndCmnEmyArg, "Online_SndCmnEmyArg_80198290");
extern "C" void Online_SndCmnMap(CpuContext* ctx) {
    if (!WorldSound(ctx->gpr[4], ctx->gpr[5], kSoundMap, false, 0)) { ctx->gpr[3] = 0; return; }
    func_80198C30(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80198C30, Online_SndCmnMap, "Online_SndCmnMap_80198c30");
extern "C" void Online_SndCmnMapArg(CpuContext* ctx) {
    if (!WorldSound(ctx->gpr[4], ctx->gpr[5], kSoundMap, true, static_cast<int16_t>(ctx->gpr[6]))) { ctx->gpr[3] = 0; return; }
    func_80198FC0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80198FC0, Online_SndCmnMapArg, "Online_SndCmnMapArg_80198fc0");
extern "C" void Online_SndEmy(CpuContext* ctx) {
    if (!WorldSound(ctx->gpr[4], ctx->gpr[3] + kSndObjPos, kSoundEnemyOwn, false, 0)) { ctx->gpr[3] = 0; return; }
    func_80197650(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80197650, Online_SndEmy, "Online_SndEmy_80197650");
extern "C" void Online_SndEmyArg(CpuContext* ctx) {
    if (!WorldSound(ctx->gpr[4], ctx->gpr[3] + kSndObjPos, kSoundEnemyOwn, true, static_cast<int16_t>(ctx->gpr[5]))) { ctx->gpr[3] = 0; return; }
    func_801978F0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x801978F0, Online_SndEmyArg, "Online_SndEmyArg_801978f0");

extern "C" void Online_PlBasePreExecute(CpuContext* ctx) {
    if (PuppetIndex(ctx->gpr[3]) < 0) { func_80046AB0(ctx); return; }
    ctx->gpr[3] = 1;
}
REGISTER_NATIVE_FUNCTION_AS(0x80046AB0, Online_PlBasePreExecute, "Online_PlBasePreExecute_80046ab0");

extern "C" void Online_PyPostExecute(CpuContext* ctx) {
    const uint32_t a = ctx->gpr[3];
    if (PuppetIndex(a) < 0) {
        func_801450A0(ctx);
        return;
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x801450A0, Online_PyPostExecute, "Online_PyPostExecute_801450a0");

extern "C" void Online_PyDraw(CpuContext* ctx) {
    const int index = PuppetIndex(ctx->gpr[3]);
    if (index >= 0 && !g.puppets[index].shown) { ctx->gpr[3] = 1; return; }
    func_80145A60(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80145A60, Online_PyDraw, "Online_PyDraw_80145a60");

// Puppets touch the local player (stomping, bumping) and nothing else.
bool PlayersTouching() { return g.active && g.inCourse && g.localSlot >= 0; }

// An item two players go for at once: each took it in their own game, before either heard of the other. Taken at
// once when no other player could get to it before hearing of that. Else the lowest player's game in this area says
// whose it is, the nearer one's: asked on the way to it, so the answer is mostly there before the touch.
namespace {
int ItemJudge() {
    OnlineClient::View view;
    OnlineClient::GetView(view);
    const double now = OnlineClient::NowMs();
    for (int i = 0; i < g.localSlot && i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& p = view.peers[i];
        if (!p.connected || p.samples == 0 || now - p.recent[0].arrivedMs > 1000.0) continue;
        if (p.recent[0].state.course == g.course && p.recent[0].state.area == g.area) return i;
    }
    return g.localSlot;
}
void SendItemWord(uint64_t key, uint32_t what, int slot, float away) {
    Event e;
    e.type = kEvShot;   // live only
    e.course = g.course;
    e.a = static_cast<uint32_t>(g.area) << 24;
    e.b = kItemAskTag | what;
    e.c = static_cast<uint32_t>(key >> 32);
    e.d = static_cast<uint32_t>(key);
    e.f = static_cast<uint32_t>(slot);
    e.g = static_cast<uint32_t>(std::clamp(away, 0.0f, 9999.0f));
    OnlineClient::SendEvent(e);
}
// (The judge keeps it for a player longer than that player counts on it: the word takes a while to get there.)
constexpr uint32_t kItemKeptFor = 40, kItemOursFor = 20, kItemAskFor = 45, kItemAskAgain = 12;
constexpr float kItemAsk = 56.0f;    // asked for ahead from here (further off it kept it from the others for nothing)
constexpr float kItemRace = 120.0f;   // how far a player gets before hearing that it is gone, on a slow line
float ItemAway(uint32_t item, uint32_t player) {
    return std::hypot(RdF(player + kActPos) - RdF(item + kActPos), RdF(player + kActPos + 4) - RdF(item + kActPos + 4));
}
bool ItemRace(uint32_t item) {
    for (int i = 1; i < kMaxPlayers; ++i) {
        const Puppet& p = g.puppets[i];
        if (p.shown && !p.dead && InRam(p.actor) && ItemAway(item, p.actor) < kItemRace) return true;
    }
    return false;
}
bool ItemOurs(uint64_t key) {
    auto given = g.itemGiven.find(key);
    return given != g.itemGiven.end() && given->second.slot == g.localSlot && g.seq - given->second.at < kItemOursFor;
}
// Our player touches it: not yet its to take?
bool ItemHeldOff(uint32_t item) {
    auto net = g.actorToNet.find(item);
    if (net == g.actorToNet.end() || g.localSlot < 0) return false;
    const uint64_t key = net->second;
    if (ItemOurs(key) || !ItemRace(item)) return false;
    if (ItemJudge() == g.localSlot) {
        auto given = g.itemGiven.find(key);
        if (given != g.itemGiven.end() && given->second.slot != g.localSlot && g.seq - given->second.at < kItemKeptFor) return true;
        g.itemGiven[key] = {g.localSlot, g.seq};
        return false;
    }
    auto [wait, first] = g.itemTouched.try_emplace(key, g.seq);
    if (first && g.itemWaitLogs++ < 60) OLOG("online: at an item before the word whose it is: a moment\n");
    if (g.seq - wait->second > 4 * kItemAskFor) wait->second = g.seq;   // (another time)
    return g.seq - wait->second < kItemAskFor;   // (no word at all: it is taken)
}
// Every frame: near an item another player is near too, it is asked for ahead.
void ItemsAhead() {
    if (g.netItems.empty() || g.localSlot < 0 || !InRam(g.localPlayer) || g.localDead || g.coop || g.tearingDown) return;
    int judge = -1;
    for (const auto& [key, item] : g.netItems) {
        if (item.profile != kProfileItem || !InRam(item.actor)) continue;
        const float away = ItemAway(item.actor, g.localPlayer);
        const auto was = g.itemAwayWas.find(key);
        const bool nearing = was == g.itemAwayWas.end() || away < was->second - 0.1f;
        g.itemAwayWas[key] = away;
        if (away > kItemAsk || (!nearing && away > 24.0f)) continue;   // (only standing by, it is not kept from the others)
        if (!ItemRace(item.actor)) continue;
        if (judge < 0) judge = ItemJudge();
        if (judge == g.localSlot) return;
        auto asked = g.itemAsked.find(key);
        if (asked != g.itemAsked.end() && g.seq - asked->second < kItemAskAgain) continue;
        g.itemAsked[key] = g.seq;
        SendItemWord(key, 0, judge, away);
    }
}
void ApplyItemAsk(const Event& e) {
    if (!g.inCourse || g.coop || g.tearingDown || g.localSlot < 0 || e.course != g.course || (e.a >> 24) != g.area) return;
    const uint64_t key = static_cast<uint64_t>(e.c) << 32 | e.d;
    auto net = g.netItems.find(key);
    if ((e.b & 0xFFu) == 0) {   // asked for
        if (static_cast<int>(e.f) != g.localSlot || g.killed.count(key) != 0) return;   // (gone: they hear of that)
        if (net == g.netItems.end() || !InRam(net->second.actor)) return;
        auto given = g.itemGiven.find(key);
        const uint32_t age = given != g.itemGiven.end() ? g.seq - given->second.at : kItemKeptFor;
        if (age < kItemKeptFor && given->second.slot != static_cast<int>(e.slot)) return;   // another's for now
        const bool here = InRam(g.localPlayer) && !g.localDead;
        if (here && ItemAway(net->second.actor, g.localPlayer) <= static_cast<float>(e.g)) return;   // ours is nearer
        g.itemGiven[key] = {static_cast<int>(e.slot), g.seq};
        SendItemWord(key, 1, e.slot, 0.0f);
        if (g.itemWaitLogs++ < 60) OLOG("online: two at an item: player %d is nearer, it is theirs\n", e.slot + 1);
        return;
    }
    const int to = static_cast<int>(e.f);
    g.itemGiven[key] = {to, g.seq};
    if (to != g.localSlot) return;
    // (Our player touched it before the word came, and may have run on past it: it comes to them.)
    auto wait = g.itemTouched.find(key);
    if (wait == g.itemTouched.end() || g.seq - wait->second >= kItemAskFor) return;
    if (net != g.netItems.end() && InRam(net->second.actor) && !g.localDead && InRam(g.localPlayer) &&
        ItemAway(net->second.actor, g.localPlayer) < 80.0f) g.touchActors[net->second.actor] = 20;
}
}  // namespace

// ---- donut blocks ----
// A donut stepped on: its tile goes, and an actor that shakes, falls and grows back in its place puts the tile back
// (dBlockMng_c::chikuwaCreate_set). Shared as plain tile changes, the others had the tile gone and no actor, and one
// coming in later had it gone for good, the donut still drawn. Every game does its own, set off together.
constexpr uint32_t kProfileDonut = 468;
constexpr uint32_t kDonutRiders = 1724;   // s8[4]: who stands on it (-1), read and cleared each frame
extern "C" void func_80088CF0(CpuContext* ctx);
extern "C" void Online_DonutSet(CpuContext* ctx) {
    const uint32_t at = ctx->gpr[4];
    if (g.active && g.inCourse && !g.coop && !g.applyingRemote && !g.tearingDown && InMem(at) && Memory::Read32(ctx->gpr[3]) == 0) {
        Event e;
        e.type = kEvShot;   // live only
        e.course = g.course;
        e.a = static_cast<uint32_t>(g.area) << 24;
        e.b = kDonutTag;
        e.c = Memory::Read32(at);
        e.d = Memory::Read32(at + 4);
        OnlineClient::SendEvent(e);
    }
    ++g.donutDepth;
    func_80088CF0(ctx);
    --g.donutDepth;
}
REGISTER_NATIVE_FUNCTION_AS(0x80088CF0, Online_DonutSet, "Online_DonutSet_80088cf0");

namespace {
void ApplyDonut(const Event& e) {
    if (!g.inCourse || g.coop || g.tearingDown || e.course != g.course || (e.a >> 24) != g.area || g.courseFrames <= 30) return;
    float x, y;
    std::memcpy(&x, &e.c, 4);
    std::memcpy(&y, &e.d, 4);
    if (!std::isfinite(x) || !std::isfinite(y) || std::fabs(x) > 60000.0f || std::fabs(y) > 60000.0f) return;
    GuestCall unit;   // set off here already (we stepped on it too)?
    unit.c->gpr[3] = Memory::Read32(unit.c->gpr[13] - 22704);
    unit.c->gpr[4] = static_cast<uint32_t>(static_cast<int>(x)) & 0xFFFF;
    unit.c->gpr[5] = static_cast<uint32_t>(static_cast<int>(-y)) & 0xFFFF;
    unit.c->gpr[6] = 0;
    if (!InMem(unit.c->gpr[3]) || (unit.Run(kFnGetMaskedUnit) & 0xFFFF) == 0) return;
    GuestCall call;
    const uint32_t mgr = Memory::Read32(call.c->gpr[13] - 22632);
    if (!InRam(mgr)) return;
    const uint32_t at = call.Scratch(0);
    Memory::Write32(at, e.c);
    Memory::Write32(at + 4, e.d);
    call.c->gpr[3] = mgr;
    call.c->gpr[4] = at;
    const bool was = g.applyingRemote;
    g.applyingRemote = true;
    call.Run(0x80088CF0u);
    g.applyingRemote = was;
    if (g.donutLogs++ < 60) OLOG("online: player %d sets off the donut block at %.0f,%.0f: here too\n", e.slot + 1, x, y);
}

// About to run: the stand-ins on it stand on it (its own check is made by a player's moves, which they do not run).
void DonutRiders(uint32_t actor) {
    Game::Donut& d = g.donuts[actor];
    const uint32_t id = Memory::Read32(actor);
    if (d.id != id || g.seq - d.seen > 5) d = {id, g.seq, g.seq};
    d.seen = g.seq;
    const float x = RdF(actor + kActPos), y = RdF(actor + kActPos + 4);
    for (int i = 1; i < kMaxPlayers; ++i) {
        const Puppet& p = g.puppets[i];
        if (!p.shown || p.dead || !InRam(p.actor)) continue;
        const float dx = RdF(p.actor + kActPos) - x, dy = RdF(p.actor + kActPos + 4) - y;
        // (Shown a little late: at first only near it, not yet down on it.)
        const bool fresh = g.seq - d.born < 25;
        if (std::fabs(dx) > (fresh ? 40.0f : 15.0f) || dy < (fresh ? -8.0f : -4.0f) || dy > (fresh ? 48.0f : 14.0f)) continue;
        if (!fresh && RdF(p.actor + kActSpeed + 4) > 0.5f) continue;   // jumped off
        const int n = PuppetNumber(i);
        if (n >= 0 && n < 4) Memory::Write8(actor + kDonutRiders + n, static_cast<uint8_t>(n));
    }
}
}  // namespace

extern "C" void Online_YoshiCcCallBack(CpuContext* ctx);
extern "C" void Online_CcCheckCollision(CpuContext* ctx) {
    if (g.active && g.inCourse && !g.coop && (g.aheadRun || (g.join.car && g.join.following))) {
        // Not in our place yet: no car hits ours. (Thrown while the boss's intro was run on, it flew on through all of
        // those frames, to beyond the boss.)
        const uint32_t a = Memory::Read32(ctx->gpr[3] + 4), b = Memory::Read32(ctx->gpr[4] + 4);
        if (InRam(a) && InRam(b) && Profile(a) == kProfileCar && Profile(b) == kProfileCar) { ctx->gpr[3] = 0; return; }
    }
    if (g.active && g.inCourse) {
        const uint32_t a = Memory::Read32(ctx->gpr[3] + 4), b = Memory::Read32(ctx->gpr[4] + 4);
        const int pa = PuppetIndex(a), pb = PuppetIndex(b);
        if (pa >= 0 || pb >= 0) {
            const int index = pa >= 0 ? pa : pb;
            const uint32_t other = pa >= 0 ? b : a;
            const bool ours = other == g.localPlayer || (InRam(other) && other == RideYoshi(g.localPlayer));
            if (ours && other != g.localPlayer && g.traceProfile == 3) {
                const uint32_t ccA0 = ctx->gpr[3], ccB0 = ctx->gpr[4];
                func_8008C6E0(ctx);
                static std::unordered_set<uint64_t> seenPairs;
                if (seenPairs.insert((static_cast<uint64_t>(ccA0) << 32) ^ ccB0 ^ (static_cast<uint64_t>(ctx->gpr[3]) << 63)).second) {
                    OLOG("online: puppet %d vs our Yoshi: cc %08X/%08X kinds %02X/%02X -> %u\n", index, ccA0, ccB0,
                         Memory::Read8(ccA0 + kCcAttack), Memory::Read8(ccB0 + kCcAttack), ctx->gpr[3]);
                }
                return;
            }
            if (!g.puppets[index].shown || PuppetIndex(other) >= 0 || !ours) {
                ctx->gpr[3] = 0;
                return;
            }
        }
    }
    if (g.active && g.inCourse && InRam(g.localPlayer)) {
        // What another player holds does not touch ours: with the button held it was picked up out of their hands,
        // and let go of again, every other frame.
        const uint32_t a = Memory::Read32(ctx->gpr[3] + 4), b = Memory::Read32(ctx->gpr[4] + 4);
        const uint32_t yoshi = g.yoshis.empty() ? 0 : RideYoshi(g.localPlayer);
        const auto mine = [&](uint32_t x) { return x == g.localPlayer || (yoshi != 0 && x == yoshi); };
        if ((mine(a) && InStandInsHands(b)) || (mine(b) && InStandInsHands(a))) { ctx->gpr[3] = 0; return; }
    }
    if (g.active && g.inCourse && !g.yoshiKeys.empty()) {
        // A Yoshi another player rides touches only us here: enemies and the rest meet it in its rider's game.
        const uint32_t a = Memory::Read32(ctx->gpr[3] + 4), b = Memory::Read32(ctx->gpr[4] + 4);
        for (const auto& [one, other] : {std::pair<uint32_t, uint32_t>{a, b}, {b, a}}) {
            auto yk = g.yoshiKeys.find(one);
            if (yk == g.yoshiKeys.end() || !RiddenElsewhere(yk->second)) continue;
            if (other != g.localPlayer && !(InRam(other) && other == RideYoshi(g.localPlayer))) { ctx->gpr[3] = 0; return; }
        }
    }
    if (g.active && g.inCourse && !g.coop && InRam(g.localPlayer)) {
        const uint32_t a = Memory::Read32(ctx->gpr[3] + 4), b = Memory::Read32(ctx->gpr[4] + 4);
        const uint32_t yoshi = g.yoshis.empty() ? 0 : RideYoshi(g.localPlayer);
        const bool aMine = a == g.localPlayer || (yoshi != 0 && a == yoshi), bMine = b == g.localPlayer || (yoshi != 0 && b == yoshi);
        if (aMine != bMine) {
            const uint32_t other = aMine ? b : a;
            if (!g.safeTill.empty()) {   // a boss another player has just hit: as after a hit of our own
                auto safe = g.safeTill.find(other);
                if (safe != g.safeTill.end() && static_cast<int32_t>(safe->second - g.seq) > 0) { ctx->gpr[3] = 0; return; }
            }
            if (Profile(other) == kProfileItem && g.actorToNet.count(other) != 0) {
                // (This runs for every two things about, touching or not: the game's own check first, only asked,
                // with nothing done about it. Taken for a touch, an item near our player flew to it.)
                CpuContext ask = *ctx;
                ask.gpr[5] = 0;
                func_8008C6E0(&ask);
                if (ask.gpr[3] == 0 || ItemHeldOff(other)) { ctx->gpr[3] = 0; return; }
                if (g.traceProfile == 8) {
                    static uint64_t last = 0;
                    if (const uint64_t key = g.actorToNet[other]; key != last) { last = key; OLOG("online: item %012llX: our player touches it\n", static_cast<unsigned long long>(key)); }
                }
            }
        }
    }
    const uint32_t ccA = ctx->gpr[3], ccB = ctx->gpr[4];
    uint32_t metEnemy = 0, metState = 0;   // what our player may be touching, as it was before
    if (g.active && g.inCourse && InRam(g.localPlayer)) {
        const uint32_t a = Memory::Read32(ccA + 4), b = Memory::Read32(ccB + 4);
        const uint32_t yoshi = g.yoshis.empty() ? 0 : RideYoshi(g.localPlayer);
        const bool aMine = a == g.localPlayer || (yoshi != 0 && a == yoshi), bMine = b == g.localPlayer || (yoshi != 0 && b == yoshi);
        metEnemy = aMine == bMine ? 0 : (aMine ? b : a);
        if (InRam(metEnemy) && Memory::Read8(metEnemy + kActKind) == kKindEnemy) metState = EnemyState(metEnemy);
    }
    func_8008C6E0(ctx);
    if (ctx->gpr[3] != 0 && metState != 0) {
        auto from = g.touchFrom.find(metEnemy);
        if (from == g.touchFrom.end() || g.seq - from->second.at > 8) g.touchFrom[metEnemy] = {metState, g.seq};
    }
    // The Yoshi we ride coming down on another player on foot: the game's own test never has the two touching (it
    // came down through them to the ground; in couch co-op it bounces off their head). Tested here, by where they
    // are, and given to the Yoshi's own check, which decides.
    if (ctx->gpr[3] == 0 && PlayersTouching() && !g.coop && !g.applyingRemote && InRam(g.localPlayer) && !g.yoshis.empty()) {
        const uint32_t yoshi = RideYoshi(g.localPlayer);
        const uint32_t yc = yoshi == 0 ? 0 : (ccA == yoshi + kPyBodyCc ? ccA : (ccB == yoshi + kPyBodyCc ? ccB : 0));
        const uint32_t pc = yc == 0 ? 0 : (yc == ccA ? ccB : ccA);
        const uint32_t who = pc != 0 ? Memory::Read32(pc + 4) : 0;
        const int pi = InRam(who) ? PuppetIndex(who) : -1;
        if (pi >= 1 && pc == who + kPyBodyCc && !g.puppets[pi].riding && g.puppets[pi].shown &&
            RdF(yoshi + kActSpeed + 4) < 0.0f && (Memory::Read32(yoshi + 4308) & 1u) == 0) {
            const float dx = RdF(yoshi + kActPos) - RdF(who + kActPos), dy = RdF(yoshi + kActPos + 4) - RdF(who + kActPos + 4);
            const float head = Memory::Read32(who + kPyPowerup) == 0 || Memory::Read32(who + kPyPowerup) == 3 ? 14.0f : 30.0f;
            if (std::fabs(dx) < 14.0f && dy > head - 12.0f && dy <= head) {
                CpuContext touch = *ctx;
                touch.gpr[3] = yc;
                touch.gpr[4] = pc;
                Online_YoshiCcCallBack(&touch);
            }
        }
    }
    // Our player (or the Yoshi it rides) touching something: it may take over running that (OwnEnemy).
    if (ctx->gpr[3] != 0 && g.active && g.inCourse && InRam(g.localPlayer)) {
        const uint32_t a = Memory::Read32(ccA + 4), b = Memory::Read32(ccB + 4);
        const uint32_t yoshi = g.yoshis.empty() ? 0 : RideYoshi(g.localPlayer);
        const bool aMine = a == g.localPlayer || (yoshi != 0 && a == yoshi);
        const bool bMine = b == g.localPlayer || (yoshi != 0 && b == yoshi);
        if (aMine && !bMine) g.localTouch[b] = g.seq;
        else if (bMine && !aMine) g.localTouch[a] = g.seq;
    }
    // A shot touching something: whose it was (DamageTick).
    if (ctx->gpr[3] != 0 && g.active && g.inCourse) {
        const uint32_t a = Memory::Read32(ccA + 4), b = Memory::Read32(ccB + 4);
        const auto shot = [](uint32_t x) {
            const uint16_t pr = Profile(x);
            return pr == kProfileFireBall || pr == kProfileIceBall || pr == kProfileHammer || pr == kProfileCarShot || pr == kProfileShownShot;
        };
        if (shot(a) != shot(b)) {
            const uint32_t s = shot(a) ? a : b, met = s == a ? b : a;
            const bool shown = g.shownShots.count(Memory::Read32(s)) != 0;
            if (Profile(s) == kProfileShownShot && (Memory::Read32(met + 0x60) == kCaptainBowserVt || Profile(met) == kProfileMeteor)) {
                // Another player's shot, as seen here, at Bowser: it bursts, and what it does to him their game tells (ApplyHits).
                ctx->gpr[3] = 0;
                if (Memory::Read8(s + 11) == 0) {
                    GuestCall burst;
                    const uint32_t at = burst.Scratch(0), turn = burst.Scratch(16), scale = burst.Scratch(32);
                    for (uint32_t i = 0; i < 3; ++i) {
                        Memory::Write32(at + 4 * i, Memory::Read32(s + kActPos + 4 * i));
                        Memory::WriteFloat32(scale + 4 * i, 1.0f);
                    }
                    Memory::Write32(turn, 0); Memory::Write32(turn + 4, 0);
                    burst.c->gpr[3] = 0x80E59534u;   // "Wm_en_killervanish"
                    burst.c->gpr[4] = 0;
                    burst.c->gpr[5] = at;
                    burst.c->gpr[6] = turn;
                    burst.c->gpr[7] = scale;
                    burst.Run(0x8016C890u);
                    GuestCall gone;
                    gone.c->gpr[3] = s;
                    gone.c->gpr[4] = 1;
                    gone.Run(kFnDeleteActor);
                }
            } else {
                g.shotHits[met] = {g.seq, shown};
            }
        }
    }
    // The local player's ground pound landing on a remote player: that player's game is told (the
    // game here does not hurt a posed player).
    if (ctx->gpr[3] != 0 && PlayersTouching() && InRam(g.localPlayer)) {
        // (On a Yoshi the pound is the Yoshi's: its own attack box, in the same place of the class both come from.)
        const uint32_t pounder = RideYoshi(g.localPlayer) != 0 ? RideYoshi(g.localPlayer) : g.localPlayer;
        const uint32_t attackCc = pounder + kPyAttackCc;
        const uint32_t other = ccA == attackCc ? ccB : (ccB == attackCc ? ccA : 0);
        const int victim = other != 0 ? PuppetIndex(Memory::Read32(other + 4)) : -1;
        if (victim >= 0 && other == Memory::Read32(other + 4) + kPyBodyCc &&
            Memory::Read8(attackCc + kCcAttack) == kAttackHipAttack) {
            const uint32_t before = g.sentHits;
            SendPlayerHit(victim, 2);
            if (g.sentHits != before) {
                GuestCall fx;
                fx.c->gpr[3] = g.localPlayer;
                fx.Run(kFnVsPlHipEffect);
            }
        }
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x8008C6E0, Online_CcCheckCollision, "Online_CcCheckCollision_8008c6e0");

// Players and remote players touching. No pushing side to side (each game would push its own player
// its own way). On top: the local player hops on a remote one's head (PlayerJumpDai, as in co-op), and that one is
// told it was stomped; its own game squashes it. A remote player's own reactions (bouncing, riding,
// being squashed or ground-pounded) are its game's, never done here.
extern "C" void Online_CcCheckStamp(CpuContext* ctx) {
    if (!PlayersTouching()) { func_80141A60(ctx); return; }
    const uint32_t self = Memory::Read32(ctx->gpr[3] + 4), other = Memory::Read32(ctx->gpr[4] + 4);
    if (PuppetIndex(self) >= 0) { ctx->gpr[3] = 0; return; }
    const int under = PuppetIndex(other);
    if (under < 0 && self == g.localPlayer && InRam(other)) {
        auto yk = g.yoshiKeys.find(other);
        if (yk != g.yoshiKeys.end() && RiddenElsewhere(yk->second) && Memory::Read32(other + kYoshiRider) == 0) {
            // Landing on a Yoshi another player rides: as in co-op, the game sees its rider (+5412) and we
            // bounce off it, not get on it (refused then, we stood stuck inside it). Its copy here keeps
            // no rider of its own: for this check only, its rider's stand-in.
            const int rp = PuppetOfSlot(g.yoshiRemoteSlot[yk->second]);
            const uint32_t stand = rp >= 1 && InRam(g.puppets[rp].actor) && g.puppets[rp].shown ? g.puppets[rp].actor : 0;
            if (stand != 0 && Memory::Read32(stand + 932) != 0) { ctx->gpr[3] = 0; return; }   // squashed: only just landed on
            if (stand != 0 && RdF(self + kActSpeed + 4) < 0.0f && !MayBounceOff(rp)) { ctx->gpr[3] = 0; return; }
            const float vy = RdF(self + kActSpeed + 4);
            Memory::Write32(other + kYoshiRider, stand != 0 ? Memory::Read32(stand) : 0xFFFFFFFFu);
            if (stand != 0) { g.stampOn = rp; g.stampYoshi = other; }   // (the bounce is off the rider's head)
            func_80141A60(ctx);
            g.stampOn = -1;
            g.stampYoshi = 0;
            Memory::Write32(other + kYoshiRider, 0);
            if (vy < -0.5f && (Memory::Read32(self + 4308) & 1u) == 0 && (ctx->gpr[3] != 0 ? g.landYoshiLogs < 40 : g.landYoshiLogs < 10)) {
                ++g.landYoshiLogs;
                OLOG("online: came down on player %d's Yoshi, ridden: %s\n", g.yoshiRemoteSlot[yk->second] + 1,
                     ctx->gpr[3] != 0 ? "bounced off its rider" : "not from above");
            }
            return;
        }
    }
    if (under < 0 || self != g.localPlayer) { func_80141A60(ctx); return; }
    if (RdF(self + kActSpeed + 4) < 0.0f && !MayBounceOff(under)) { ctx->gpr[3] = 0; return; }
    g.stampOn = under;
    g.stampCc = ctx->gpr[3];
    const float vy = RdF(self + kActSpeed + 4);
    char pre[300] = "";
    if (g.traceProfile == 3 && vy < -2.1f) {
        int n = 0;
        for (uint32_t a : {self, other}) {
            n += std::snprintf(pre + n, sizeof(pre) - n, " [4308 %08X 932 %08X st", Memory::Read32(a + 4308), Memory::Read32(a + 932));
            for (int i = 0; i < 6; ++i) n += std::snprintf(pre + n, sizeof(pre) - n, " %08X", Memory::Read32(a + kPyStatus + 4 * i));
            n += std::snprintf(pre + n, sizeof(pre) - n, " bg %08X %08X]", Memory::Read32(a + 5216), Memory::Read32(a + 5220));
        }
    }
    func_80141A60(ctx);
    if (pre[0] != 0 && g.headLogs++ < 40) OLOG("online: stamp check -> %u:%s\n", ctx->gpr[3], pre);
    g.stampOn = -1;
    if (ctx->gpr[3] != 0) ODBG("online: landed on puppet %d (speed y %.2f)\n", under, vy);
}
REGISTER_NATIVE_FUNCTION_AS(0x80141A60, Online_CcCheckStamp, "Online_CcCheckStamp_80141a60");

// Our Yoshi touching another player, on foot or on a Yoshi of their own (daYoshi_c's contact callback): coming
// down on them it bounces off their head, as in co-op. The game itself passed over a Yoshi with no rider, which
// theirs has not here. Nothing else of it: no pushing, no hurting (that is each game's own).
extern "C" void func_80152130(CpuContext* ctx);  // daYoshi_c::ccCallBack(cc, cc)
extern "C" void func_80152020(CpuContext* ctx);  // daYoshi_c::ccCheckStamp(cc, cc)
extern "C" void Online_YoshiCcCallBack(CpuContext* ctx) {
    if (!PlayersTouching() || g.yoshis.empty()) { func_80152130(ctx); return; }
    const uint32_t otherCc = ctx->gpr[4];
    const uint32_t self = Memory::Read32(ctx->gpr[3] + 4), other = Memory::Read32(otherCc + 4);
    if (!InRam(other) || self != RideYoshi(g.localPlayer)) { func_80152130(ctx); return; }
    int under = PuppetIndex(other);
    uint32_t theirYoshi = 0;
    if (under < 0) {
        auto yk = g.yoshiKeys.find(other);
        if (yk == g.yoshiKeys.end() || !RiddenElsewhere(yk->second)) { func_80152130(ctx); return; }
        under = PuppetOfSlot(g.yoshiRemoteSlot[yk->second]);
        theirYoshi = other;
    }
    if (under < 1 || !g.puppets[under].shown || !InRam(g.puppets[under].actor)) return;
    const uint32_t stand = g.puppets[under].actor;
    if (theirYoshi == 0 && otherCc != stand + kPyBodyCc) return;
    const uint32_t justOff = Memory::Read32(self + 936);   // (the one it has just hopped off)
    if (justOff == stand || justOff == other || Memory::Read32(stand + 932) != 0) return;
    const float vy = RdF(self + kActSpeed + 4);
    const bool air = (Memory::Read32(self + 4308) & 1u) == 0;
    if (air && vy < 0.0f && Memory::Read32(self + kPyStateNow) == 0x80376DC4u) {
        // Our Yoshi's ground pound (daYoshi_c::StateID_HipAttack) coming down on another player, on foot or on a
        // Yoshi: in couch co-op they are knocked down flat (a rider off their Yoshi, which stays) and ours goes on
        // to the ground. Their game does it to them, told as for a ground pound on foot; here it did nothing at all.
        const uint32_t before = g.sentHits;
        SendPlayerHit(under, 2);
        if (g.sentHits != before) OLOG("online: our Yoshi ground-pounded player %d%s\n", ServerSlotOfPuppet(under) + 1, theirYoshi != 0 || g.puppets[under].riding ? ", on a Yoshi" : "");
        return;
    }
    if (vy < 0.0f && !MayBounceOff(under)) return;
    g.stampOn = under;
    g.stampYoshi = theirYoshi;
    g.stampBy = self;
    func_80152020(ctx);
    g.stampOn = -1;
    g.stampYoshi = 0;
    g.stampBy = 0;
    if (air && vy < -0.5f && (ctx->gpr[3] != 0 ? g.landYoshiLogs < 40 : g.landYoshiLogs < 10)) {
        ++g.landYoshiLogs;
        OLOG("online: our Yoshi came down on player %d%s: %s\n", ServerSlotOfPuppet(under) + 1,
             theirYoshi != 0 || g.puppets[under].riding ? ", on a Yoshi" : "", ctx->gpr[3] != 0 ? "bounced off" : "not from above");
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x80152130, Online_YoshiCcCallBack, "Online_YoshiCcCallBack_80152130");

extern "C" void Online_SetPlayerJumpDai(CpuContext* ctx) {
    if (!PlayersTouching()) { func_80049C70(ctx); return; }
    if (PuppetIndex(ctx->gpr[3]) >= 0) { ODBG("online: puppet would ride: not here\n"); ctx->gpr[3] = 0; return; }
    if (g.stampOn >= 1 && g.stampYoshi != 0 && ctx->gpr[4] == g.stampYoshi) ctx->gpr[4] = g.puppets[g.stampOn].actor;
    if (g.stampOn < 0 || PuppetIndex(ctx->gpr[4]) != g.stampOn ||
        (ctx->gpr[3] != g.localPlayer && (g.stampBy == 0 || ctx->gpr[3] != g.stampBy))) { func_80049C70(ctx); return; }
    // Landed on a remote player: as in couch co-op, a few frames on its head (it squashes a little) and
    // a hop off (higher with jump held), the game's own PlayerJumpDai with the stand-in under us. Its
    // game squashes it for everyone else.
    const int under = g.stampOn;
    func_80049C70(ctx);
    if (ctx->gpr[3] != 0) SendPlayerHit(under, 1);
}
REGISTER_NATIVE_FUNCTION_AS(0x80049C70, Online_SetPlayerJumpDai, "Online_SetPlayerJumpDai_80049c70");

extern "C" void Online_SetStampPlayerJump(CpuContext* ctx) {
    if (PlayersTouching() && PuppetIndex(ctx->gpr[3]) >= 0) return;
    func_80053E60(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80053E60, Online_SetStampPlayerJump, "Online_SetStampPlayerJump_80053e60");

extern "C" void Online_SetStampReduction(CpuContext* ctx) {
    if (PlayersTouching() && !g.applyingRemote) {
        const int puppet = g.stampYoshi != 0 && ctx->gpr[3] == g.stampYoshi ? g.stampOn : PuppetIndex(ctx->gpr[3]);
        if (puppet >= 0) {   // the local player stomped a remote one (its own game squashes it; a stand-in,
            SendPlayerHit(puppet, 1);   // never run, would keep the squash's timer and never be landed on again)
            return;
        }
        if (ctx->gpr[3] == g.localPlayer) return;   // only ever by a remote player: its game says so
    }
    func_80053DF0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80053DF0, Online_SetStampReduction, "Online_SetStampReduction_80053df0");

extern "C" void Online_SetHipAttackDamagePlayer(CpuContext* ctx) {
    if (PlayersTouching() && !g.applyingRemote) {
        const int victim = PuppetIndex(ctx->gpr[3]), attacker = PuppetIndex(ctx->gpr[4]);
        if (victim >= 0) {
            if (ctx->gpr[4] == g.localPlayer) SendPlayerHit(victim, 2);
            return;
        }
        if (attacker >= 0) {   // a remote player's ground pound on us: its game says so
            ODBG("online: ground pound by puppet %d: not here\n", attacker);
            return;
        }
    }
    func_80054230(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80054230, Online_SetHipAttackDamagePlayer, "Online_SetHipAttackDamagePlayer_80054230");

// Remote players never hurt or crush this one here (their game says what they did to it).
bool ByPuppet(CpuContext* ctx, const char* what) {
    if (!PlayersTouching() || g.applyingRemote || PuppetIndex(ctx->gpr[4]) < 0) return false;
    ODBG("online: %s of %s by puppet %d: not here\n", what, ctx->gpr[3] == g.localPlayer ? "us" : "someone",
         PuppetIndex(ctx->gpr[4]));
    return true;
}

extern "C" void Online_PyDamage(CpuContext* ctx) {
    if (ByPuppet(ctx, "damage")) { ctx->gpr[3] = 0; return; }
    func_801460F0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x801460F0, Online_PyDamage, "Online_PyDamage_801460f0");

extern "C" void Online_PyForcedDamage(CpuContext* ctx) {
    if (ByPuppet(ctx, "forced damage")) { ctx->gpr[3] = 0; return; }
    func_801461D0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x801461D0, Online_PyForcedDamage, "Online_PyForcedDamage_801461d0");

extern "C" void Online_BgPressReq(CpuContext* ctx) {
    if (ByPuppet(ctx, "crush")) return;
    func_80056370(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80056370, Online_BgPressReq, "Online_BgPressReq_80056370");

extern "C" void Online_SetCcPlayerRev(CpuContext* ctx) {
    if (PlayersTouching()) {
        const uint32_t a = Memory::Read32(ctx->gpr[4] + 4), b = Memory::Read32(ctx->gpr[5] + 4);
        if (PuppetIndex(ctx->gpr[3]) >= 0 || PuppetIndex(a) >= 0 || PuppetIndex(b) >= 0) return;   // no side pushes
    }
    func_80053940(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80053940, Online_SetCcPlayerRev, "Online_SetCcPlayerRev_80053940");

// Course sprites taken out of the course for good (defeated, collected) go to the room. The game
// removes a sprite's actor three ways: scrolled out of view (dActor_c::ActorScrOutCheck ->
// deleteActor(0): it comes back when scrolled in again), deleteActor otherwise, or plain
// fBase_c::deleteRequest (defeated and collected things: the sprite stays "out", so never comes back).
void SpriteTaken(uint32_t actor, const char* how) {
    if (!g.active || !g.inCourse || g.applyingRemote || g.scrollOutDepth > 0 || g.tearingDown || !InRam(actor)) return;
    if (PuppetIndex(actor) >= 0) return;
    // Taken by this player: about where this player is (within a screen or so).
    if (!InRam(g.localPlayer)) return;
    const float dx = RdF(actor + kActPos) - RdF(g.localPlayer + kActPos);
    const float dy = RdF(actor + kActPos + 4) - RdF(g.localPlayer + kActPos + 4);
    if (std::fabs(dx) > 320.0f || std::fabs(dy) > 240.0f) return;
    const uint32_t flag = Memory::Read32(actor + kActSpawnFlag);
    if (!InRam(flag)) return;
    auto it = g.flagToKey.find(flag);
    if (it == g.flagToKey.end()) return;
    auto own = g.flagToActor.find(flag);
    if (own == g.flagToActor.end() || own->second != actor) return;   // not (any longer) that sprite's actor
    g.flagToActor.erase(own);
    // Red coins and their ring: everyone's (ReportRed).
    const uint16_t type = static_cast<uint16_t>(it->second >> 32);
    if (type == kSpriteRedCoin || type == kSpriteRedRing) { ReportRed(it->second, how); return; }
    ReportKill(it->second, how, actor);
}

// A course sprite gone for good here: the room hears of it (once).
void ReportKill(uint64_t key, const char* how, uint32_t actor) {
    const uint16_t type = static_cast<uint16_t>(key >> 32);
    if (type == kSpriteRedCoin || type == kSpriteRedRing) return;   // (told by ReportRed)
    if (!g.killed.insert(key).second) return;
    if (type == kSpriteCar) OLOG("online: clown car %012llX gone here (%s, from %08X)\n", static_cast<unsigned long long>(key), how, g.deleteCaller);
    if (IsDropKey(key) && !OthersInCourse()) return;   // (nobody else has it, nor will)
    Event e;
    e.type = kEvKill;
    e.course = g.course;
    e.a = static_cast<uint32_t>(((key >> 48) & 0xFF) << 16 | ((key >> 32) & 0xFFFF));
    e.b = static_cast<uint32_t>(key & 0xFFFFFFFFu);
    if (g.bossKeys.count(key) != 0 || (InRam(actor) && IsBoss(actor))) {
        g.bossKeys.insert(key);
        e.d = kKillBoss;   // the server passes every one on (one back after its room emptied, beaten again)
        OLOG("online: boss %012llX beaten here\n", static_cast<unsigned long long>(key));
    } else if (InRam(actor) && IsBobomb(actor) && EnemyState(actor) == kBombExplode) {
        e.d = kDeathBombTag;
    } else if (InRam(actor) && Memory::Read8(actor + kActKind) == kKindEnemy &&
               (Memory::Read8(actor + kEnDead) == 0 || !InRam(Memory::Read32(actor + kEnDeathState))) && IsDieState(EnemyState(actor))) {
        e.c = EnemyState(actor);
        e.d = kDeathStateTag;
    } else if (InRam(actor) && Memory::Read8(actor + kActKind) == kKindEnemy && Memory::Read8(actor + kEnDead) != 0 &&
               InRam(Memory::Read32(actor + kEnDeathInfo + 16))) {
        // How it died, so the others' copies die the same way (squashed, knocked off, ...).
        const uint32_t info = actor + kEnDeathInfo;
        e.c = Memory::Read32(info + 16);   // the death state
        e.d = kDeathTag | static_cast<uint32_t>(Memory::Read8(info + 28)) << 16 | static_cast<uint32_t>(Memory::Read8(info + 29)) << 8;
        e.e = Memory::Read32(info);
        e.f = Memory::Read32(info + 4);
        e.g = Memory::Read32(info + 8);
        e.h = Memory::Read32(info + 12);
        e.i = Memory::Read32(info + 20);
        e.j = Memory::Read32(info + 24);
    }
    OnlineClient::SendEvent(e);
    ++g.sentKills;
    ODBG("online: enemy %012llX taken (%s, profile %u) (t=%lld)\n", static_cast<unsigned long long>(key), how,
         Profile(actor), WallMs());
}

// Other players in this course (their stand-ins made here).
bool OthersInCourse() {
    if (!g.active || !g.inCourse || g.coop) return false;
    for (int i = 1; i < kMaxPlayers; ++i) if (g.puppets[i].actor != 0) return true;
    return false;
}

// An enemy that may go once off every screen: one that has left its place. (One still there does no harm, and
// blocks, coins, doors, platforms and bosses stay: what is done to them has to last.)
bool MayGoOff(uint32_t actor, uint64_t key) {
    const uint16_t profile = Profile(actor);
    if ((Memory::Read8(actor + kActKind) != kKindEnemy && !IsThrownShot(profile)) || g.killed.count(key) != 0) return false;
    if (profile == 401 || profile == 407 || profile == kProfileGoalPole || profile == kProfileItem || profile == kProfileYoshiEgg ||
        profile == kProfileYoshi) return false;   // (401, 407: coins)
    // (A Sledge Bro's hammer, daMegaHammer_c, is on the list of bosses by its name, and bosses stay: every one he threw
    // fell on below the course for as long as the course was played, in every game. 4-7: 19000 px down after 55 s.)
    const bool thrown = Memory::Read8(actor + kActKind) != kKindEnemy && IsThrownShot(profile);
    if (IsBlock(actor) || IsDoor(actor) || (SyncKind(actor) != 0 && !thrown) || IsPlatform(actor) || HeldByUs(actor)) return false;
    for (const auto& h : g.heldBy) if (h.actor == actor) return false;
    if (IsDropKey(key)) return true;
    const float x = static_cast<float>((key >> 16) & 0xFFFF), y = -static_cast<float>(key & 0xFFFF);
    return std::fabs(RdF(actor + kActPos) - x) > 96.0f || std::fabs(RdF(actor + kActPos + 4) - y) > 96.0f;
}

// dActor_c::ActorScrOutCheck: an actor off this screen goes away. Online, with others in the course, the
// course's own sprites (blocks, coins, enemies at their place...) stay loaded wherever they are, as long as the
// course is played: what the other players see and do there is here too (not made again, fresh, later).
// Enemies that have left their place go once off every player's screen, by the game's own measure of off, as on
// one shared screen. (They used to stay for good: boos followed a player over the whole course, and what had
// fallen out of it or flown off was still there, to be put in front of somebody later.) The game that runs it
// says so, the others follow (ApplyGoneOff).
extern "C" void Online_ActorScrOutCheck(CpuContext* ctx) {
    if (OthersInCourse()) {
        const uint32_t actor = ctx->gpr[3];
        const uint32_t flag = InRam(actor) ? Memory::Read32(actor + kActSpawnFlag) : 0;
        auto it = g.flagToActor.find(flag);
        if (InRam(flag) && it != g.flagToActor.end() && it->second == actor) {
            const CpuContext entry = *ctx;
            ctx->gpr[3] = 0;   // not out
            auto k = g.flagToKey.find(flag);
            if (k == g.flagToKey.end() || g.tearingDown || g.courseFrames < 60) return;
            const uint64_t key = k->second;
            const uint32_t param = Memory::Read32(kBgParameter);
            if (InRam(param) && g.killed.count(key) != 0 && Memory::Read8(actor + kActKind) == kKindEnemy && SyncKind(actor) == 0 &&
                StateName(EnemyState(actor)).find("::StateID_Die") != std::string::npos &&
                RdF(actor + kActPos + 4) < RdF(param + 0x3C) - RdF(param + 0x44) - 48.0f) {
                // Beaten, and fallen out below our screen: gone, as in the game by itself. (Kept as what is beaten is, it fell
                // on for as long as the course was played.)
                *ctx = entry;
                ++g.scrollOutDepth;
                func_80064F50(ctx);
                --g.scrollOutDepth;
                return;
            }
            if (!InRam(param) || !MayGoOff(actor, key)) return;
            // While another game runs it (and says so), that one decides.
            auto own = g.entityOwner.find(key);
            auto told = g.lastReportSeq.find(key);
            if (own != g.entityOwner.end() && own->second >= 0 && own->second != g.localSlot &&
                told != g.lastReportSeq.end() && g.seq - told->second < 60) return;
            const auto out = [&]() {
                CpuContext ask = entry;
                ask.gpr[4] |= 2u;   // (only asked: nothing goes)
                func_80064F50(&ask);
                return ask.gpr[3] != 0;
            };
            if (!out()) return;
            const float was[4] = {RdF(param + 0x38), RdF(param + 0x3C), RdF(param + 0x40), RdF(param + 0x44)};
            constexpr float kMore = 32.0f;   // (their screen as we know it is a little late)
            for (int i = 1; i < kMaxPlayers; ++i) {
                const Game::PeerScreen& scr = g.peerScreen[i];
                if (!scr.on) {
                    if (g.puppets[i].shown) return;   // here, but its screen not known: not judged
                    continue;
                }
                Memory::WriteFloat32(param + 0x38, scr.left - kMore);
                Memory::WriteFloat32(param + 0x3C, scr.top + kMore);
                Memory::WriteFloat32(param + 0x40, scr.width + 2.0f * kMore);
                Memory::WriteFloat32(param + 0x44, scr.height + 2.0f * kMore);
                const bool off = out();
                for (uint32_t n = 0; n < 4; ++n) Memory::WriteFloat32(param + 0x38 + 4 * n, was[n]);
                if (!off) return;
            }
            const float x = RdF(actor + kActPos), y = RdF(actor + kActPos + 4);
            const uint16_t profile = Profile(actor);
            *ctx = entry;
            ++g.scrollOutDepth;
            func_80064F50(ctx);
            --g.scrollOutDepth;
            if (g.flagToActor.count(flag) == 0) {   // (gone; some only ask here, and go by themselves)
                g.wentAt[key] = OnlineClient::NowMs();
                if (g.killed.count(key) == 0 && !WeLoadPlace(key)) TellGoneOff({key});   // (else NoteGoneOff told it)
                if (g.cullLogs++ < 100) {
                    OLOG("online: enemy %012llX (profile %u) off every screen at %.0f,%.0f: gone%s\n",
                         static_cast<unsigned long long>(key), profile, x, y, g.killed.count(key) != 0 ? " for good" : "");
                }
            }
            return;
        }
    }
    ++g.scrollOutDepth;
    func_80064F50(ctx);
    --g.scrollOutDepth;
}

// Every frame: where the other players' screens are, of those in this area.
void NotePeerScreens(const OnlineClient::View& view) {
    for (auto& p : g.peerScreen) p.on = false;
    for (int i = 0; i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& peer = view.peers[i];
        g.slotScreen[i].here = i != view.localSlot && peer.connected && peer.samples > 0 &&
                               peer.recent[0].state.course == g.course && peer.recent[0].state.area == g.area;
        if (g.slotScreen[i].here) std::memcpy(g.slotScreen[i].cam, peer.recent[0].state.cam, sizeof(g.slotScreen[i].cam));
        const int puppet = i == view.localSlot || !peer.connected || peer.samples == 0 ? -1 : PuppetOfSlot(i);
        if (puppet < 1 || puppet >= kMaxPlayers) continue;
        const PlayerState& st = peer.recent[0].state;
        if (st.course != g.course || st.area != g.area) continue;
        if (!(st.cam[2] > 1.0f && st.cam[2] < 4000.0f && st.cam[3] > 1.0f && st.cam[3] < 4000.0f) ||
            !(std::fabs(st.cam[0]) < 70000.0f && std::fabs(st.cam[1]) < 70000.0f)) continue;
        g.peerScreen[puppet] = {true, st.cam[0], st.cam[1], st.cam[2], st.cam[3]};
    }
}

// dActorCreateMng_c::MapActorScroolCreateCheck: the course's sprites coming onto the screen's edges are made
// (0x80068850 goes through them). Online, those coming onto another player's screen are made here too, as that
// player's game makes them: each as it comes onto it, from any side. (Before, the game's own check ran with the
// screen put on their stand-in: it only looks at the edge our own screen last went towards, and was left out for
// one well inside our screen, though theirs reaches further: a Goomba walked in for them and was never here.)
extern "C" void func_80068620(CpuContext* ctx);
extern "C" void Online_CreateSprite(CpuContext* ctx);
uint64_t KeyOfSprite(uint32_t sprite);
extern "C" void Online_SpriteScrollCreate(CpuContext* ctx) {
    const CpuContext entry = *ctx;
    func_80068620(ctx);
    if (!OthersInCourse() || g.tearingDown || g.courseFrames < 2) return;
    const uint32_t mng = entry.gpr[3], r13 = entry.gpr[13];
    if (!InRam(mng) || (Memory::Read32(r13 - 22272) & 1u) != 0 || Memory::Read8(mng + 3019) == 1) return;   // (as it does)
    const uint32_t stage = Memory::Read32(r13 - 21688), files = Memory::Read32(r13 - 22504);
    if (!InMem(stage) || !InMem(files)) return;
    const uint32_t zone = Memory::Read8(stage + 4623);
    const uint32_t file = files + Memory::Read8(stage + 4622) * 944u;
    if (Memory::Read32(file + 44) == 0) return;
    const uint32_t count = Memory::Read32(file + zone * 4 + 432), list = Memory::Read32(file + zone * 4 + 176);
    const uint32_t first = Memory::Read32(file + zone * 4 + 688);
    if (count == 0 || count > 1000 || first > 1000 || !InMem(list)) return;
    const uint32_t kSpriteTable = g.spriteTable;   // 40 bytes a sprite type: its box, how far out it is made
    if (!InMem(kSpriteTable)) return;
    // Those another game has on our screen and this one has not (SyncEntities): made, and put where they are.
    if (!g.wanted.empty()) {
        for (const auto& [key, at] : g.wanted) {
            if (IsDropKey(key)) MakeDrop(key, at.x, at.y, at.slot);
            else if (IsBubbleKey(key)) MakeItemBubble(key, at.x, at.y, at.slot);
        }
        for (uint32_t n = 0; n < count; ++n) {
            const uint32_t sprite = list + n * 16;
            auto w = g.wanted.find(KeyOfSprite(sprite));
            if (w == g.wanted.end()) continue;
            const uint64_t key = w->first;
            const Game::Wanted at = w->second;
            g.wanted.erase(w);
            const uint32_t flag = mng + first + 2016 + n;
            if ((Memory::Read8(flag) & 1u) != 0 || g.killed.count(key) != 0) continue;
            g.goneOff.erase(key);
            CpuContext make = entry;
            make.gpr[4] = sprite;
            make.gpr[5] = kSpriteTable + Memory::Read16(sprite) * 40u;
            make.gpr[6] = flag;
            make.gpr[7] = mng + first * 2 + 16 + n * 2;
            make.gpr[8] = zone;
            Online_CreateSprite(&make);
            if (!InRam(make.gpr[3])) continue;
            Memory::WriteFloat32(make.gpr[3] + kActPos, at.x);
            Memory::WriteFloat32(make.gpr[3] + kActPos + 4, at.y);
            if (g.wantedLogs++ < 60) {
                OLOG("online: enemy %012llX (profile %u) was missing here: made at %.0f,%.0f, where player %d has it\n",
                     static_cast<unsigned long long>(key), Profile(make.gpr[3]), at.x, at.y, at.slot + 1);
            }
        }
        g.wanted.clear();
    }
    for (int i = 1; i < kMaxPlayers; ++i) {
        const Game::PeerScreen& scr = g.peerScreen[i];
        const Game::ScreenTiles was = g.peerTiles[i];
        if (!scr.on || g.puppets[i].actor == 0) { g.peerTiles[i].on = false; continue; }
        const int left = static_cast<int>(scr.left), top = -static_cast<int>(scr.top);
        const Game::ScreenTiles now = {true, static_cast<int>(zone), (left - 32) >> 4,
                                       (left + static_cast<int>(scr.width) + 48) >> 4, (top - 16) >> 4,
                                       (top + static_cast<int>(scr.height) + 32) >> 4};
        const bool before = was.on && was.zone == now.zone;
        if (before && was.x0 == now.x0 && was.x1 == now.x1 && was.y0 == now.y0 && was.y1 == now.y1) continue;
        g.peerTiles[i] = now;
        for (uint32_t n = 0; n < count; ++n) {
            const uint32_t flag = mng + first + 2016 + n;
            if ((Memory::Read8(flag) & 1u) != 0) continue;   // made already, or out of the course for good
            const uint32_t sprite = list + n * 16;
            const uint32_t info = kSpriteTable + Memory::Read16(sprite) * 40u;
            if ((Memory::Read16(info + 36) & 16u) != 0 && Memory::Read8(sprite + 8) != 0) continue;
            const int cx = Memory::Read16(sprite + 2) + static_cast<int>(Memory::Read32(info + 12));
            const int cy = Memory::Read16(sprite + 4) - static_cast<int>(Memory::Read32(info + 16));
            const int hw = static_cast<int>(Memory::Read32(info + 20)), hh = static_cast<int>(Memory::Read32(info + 24));
            const int x0 = (cx - hw - Memory::Read16(info + 32)) >> 4, x1 = (cx + hw + Memory::Read16(info + 34)) >> 4;
            const int y0 = (cy - hh - Memory::Read16(info + 28)) >> 4, y1 = (cy + hh + Memory::Read16(info + 30)) >> 4;
            const auto on = [&](const Game::ScreenTiles& t) { return x1 >= t.x0 && x0 <= t.x1 && y1 >= t.y0 && y0 <= t.y1; };
            if (!on(now) || (before && on(was))) continue;
            CpuContext make = entry;
            make.gpr[4] = sprite;
            make.gpr[5] = info;
            make.gpr[6] = flag;
            make.gpr[7] = mng + first * 2 + 16 + n * 2;
            make.gpr[8] = zone;
            Online_CreateSprite(&make);
            if (g.peerMadeLogs < 200 && InRam(make.gpr[3]) && Memory::Read8(make.gpr[3] + kActKind) == kKindEnemy &&
                Profile(make.gpr[3]) != 401) {
                ++g.peerMadeLogs;
                OLOG("online: sprite %u at %u,%u made: on player %d's screen\n", Memory::Read16(sprite),
                     Memory::Read16(sprite + 2), Memory::Read16(sprite + 4), ServerSlotOfPuppet(i) + 1);
            }
        }
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x80068620, Online_SpriteScrollCreate, "Online_SpriteScrollCreate_80068620");
REGISTER_NATIVE_FUNCTION_AS(0x80064F50, Online_ActorScrOutCheck, "Online_ActorScrOutCheck_80064f50");

// daEnShell_c::cullCheck_Shell: a sliding shell off this screen is deleted, by a check of its own (not
// ActorScrOutCheck). One kicked along on another player's screen went here at once, and slid on there, unseen
// by us. Online it is out only off every player's screen; while another game runs it, that game says.
extern "C" void func_80039EF0(CpuContext* ctx);
extern "C" void Online_ShellCullCheck(CpuContext* ctx) {
    const CpuContext entry = *ctx;
    const uint32_t actor = ctx->gpr[3];
    func_80039EF0(ctx);
    if (ctx->gpr[3] == 0 || !OthersInCourse() || g.tearingDown || !InRam(actor)) return;
    const uint32_t flag = Memory::Read32(actor + kActSpawnFlag);
    auto it = g.flagToActor.find(flag);
    if (!InRam(flag) || it == g.flagToActor.end() || it->second != actor) return;   // (not one of the course's: as ever)
    if (auto k = g.flagToKey.find(flag); k != g.flagToKey.end()) {
        auto own = g.entityOwner.find(k->second);
        auto told = g.lastReportSeq.find(k->second);
        if (own != g.entityOwner.end() && own->second >= 0 && own->second != g.localSlot &&
            told != g.lastReportSeq.end() && g.seq - told->second < 60) { ctx->gpr[3] = 0; return; }
    }
    const uint32_t param = Memory::Read32(kBgParameter);
    if (!InRam(param)) return;
    const float left = RdF(param + 0x38), top = RdF(param + 0x3C), width = RdF(param + 0x40), height = RdF(param + 0x44);
    // Their camera is about on them, not quite: a little more than a screen.
    constexpr float kMore = 96.0f;
    for (int i = 1; i < kMaxPlayers && ctx->gpr[3] != 0; ++i) {
        const Puppet& pp = g.puppets[i];
        if (!pp.shown || !InRam(pp.actor)) continue;
        Memory::WriteFloat32(param + 0x38, RdF(pp.actor + kActPos) - width * 0.5f - kMore);
        Memory::WriteFloat32(param + 0x3C, RdF(pp.actor + kActPos + 4) + height * 0.5f + kMore);
        Memory::WriteFloat32(param + 0x40, width + 2.0f * kMore);
        Memory::WriteFloat32(param + 0x44, height + 2.0f * kMore);
        CpuContext again = entry;
        func_80039EF0(&again);
        ctx->gpr[3] = again.gpr[3];
        Memory::WriteFloat32(param + 0x38, left);
        Memory::WriteFloat32(param + 0x3C, top);
        Memory::WriteFloat32(param + 0x40, width);
        Memory::WriteFloat32(param + 0x44, height);
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x80039EF0, Online_ShellCullCheck, "Online_ShellCullCheck_80039ef0");

extern "C" void Online_DeleteActor(CpuContext* ctx) {
    // As they are made, Newer's clown cars go again when numbered past the players this game has (one, online): kept,
    // for the other players to be shown in (SeeToCars; out of sight till then).
    if (g.active && !g.coop && InRam(ctx->gpr[3]) && Profile(ctx->gpr[3]) == kProfileCar && Memory::Read8(ctx->gpr[3] + 1940) == 0 &&
        (Memory::Read32(ctx->gpr[3] + 4) & 0xF) > 1) {
        OLOG("online: clown car %u kept for another player\n", Memory::Read32(ctx->gpr[3] + 4) & 0xF);
        return;
    }
    g.deleteCaller = ctx->lr;
    if (ctx->lr > 0x80E34E70u && ctx->lr < 0x80E352F0u && InRam(ctx->gpr[3]) && Profile(ctx->gpr[3]) == kProfileBowserRock) ThrowBroke(ctx->gpr[3]);
    // A meteor's own hit callback taking the shot away (r30: the meteor): it bursts now.
    if (ctx->lr > 0x80E3CECCu && ctx->lr < 0x80E3D054u && InRam(ctx->gpr[30]) && Profile(ctx->gpr[30]) == kProfileMeteor) MeteorShot(ctx->gpr[30], ctx->gpr[3]);
    if (g.active && g.inCourse && g.applyingRemote && !g.respawned.empty() && InRam(ctx->gpr[3]) &&
        std::strcmp(g.deleteWhy, "beaten in front of us") != 0) {
        auto k = g.flagToKey.find(Memory::Read32(ctx->gpr[3] + kActSpawnFlag));
        if (k != g.flagToKey.end() && g.respawned.count(k->second) != 0 && g.flagToActor.count(k->first) != 0 &&
            g.flagToActor[k->first] == ctx->gpr[3]) {
            OLOG("online: boss %012llX brought back: not deleted (%s)\n", static_cast<unsigned long long>(k->second),
                 g.deleteWhy);
            g.deleteWhy = "";
            return;
        }
    }
    g.deleteWhy = "";
    if (g.active && !g.actorToNet.empty()) ItemGone(ctx->gpr[3], g.scrollOutDepth > 0);
    SpriteTaken(ctx->gpr[3], (ctx->gpr[4] & 0xFF) != 0 ? "deleteActor(1)" : "deleteActor(0)");
    const uint32_t gone = ctx->gpr[3];
    if (g.active && !g.yoshiKeys.empty()) YoshiGone(gone);
    ++g.deleteActorDepth;
    func_80064D10(ctx);
    --g.deleteActorDepth;
    if (g.active) ForgetSpriteActor(gone);
}
REGISTER_NATIVE_FUNCTION_AS(0x80064D10, Online_DeleteActor, "Online_DeleteActor_80064d10");

extern "C" void Online_DeleteRequest(CpuContext* ctx) {
    g.deleteCaller = ctx->lr;
    if (g.active && g.inCourse && !g.tearingDown && Profile(ctx->gpr[3]) == Memory::Read16(kNowScene)) {
        // Leaving on a Yoshi (a pipe, a door): it comes along, under a new key in the next area. The others kept
        // their copy of it standing here, riderless, and had two of it once we were back.
        if (!g.coop && !g.localDead && InRam(g.localPlayer)) {
            const uint32_t ridden = RideYoshi(g.localPlayer);
            auto yk = ridden != 0 ? g.yoshiKeys.find(ridden) : g.yoshiKeys.end();
            if (yk != g.yoshiKeys.end() && g.killed.insert(yk->second).second) {
                Event e;
                e.type = kEvKill;
                e.course = g.course;
                e.a = (0xFDu << 24) | static_cast<uint32_t>((yk->second >> 32) & 0xFF);
                e.b = static_cast<uint32_t>(yk->second & 0xFFFFFFu);
                OnlineClient::SendEvent(e);
                OLOG("online: we leave the area on Yoshi %012llX: gone from here for the others\n", static_cast<unsigned long long>(yk->second));
            }
        }
        g.tearingDown = true;   // the scene itself
        ODBG("online: stage scene going away\n");
    }
    if (g.active && !g.actorToNet.empty() && g.deleteActorDepth == 0) ItemGone(ctx->gpr[3], g.scrollOutDepth > 0);
    if (g.active && g.inCourse && InRam(ctx->gpr[3])) {
        const uint16_t pr = Profile(ctx->gpr[3]);
        if (pr == kProfileRedCoin || pr == kProfileRedRing) g.redTakenSeq = g.seq;
        if (pr == kProfileRedRing && !g.applyingRemote) g.redStarted = true;
    }
    if (g.deleteActorDepth == 0 && g.active && g.inCourse) SpriteTaken(ctx->gpr[3], "deleteRequest");
    const uint32_t gone = ctx->gpr[3];
    if (g.active && !g.yoshiKeys.empty() && g.deleteActorDepth == 0) YoshiGone(gone);
    func_80162510(ctx);
    if (g.active && g.inCourse) ForgetSpriteActor(gone);
}
REGISTER_NATIVE_FUNCTION_AS(0x80162510, Online_DeleteRequest, "Online_DeleteRequest_80162510");

// A sprite's key: its kind and place. Some levels have more of a kind in the very same place (the two switches at the
// end of Bowser's bridge, the coins of a pile): one key for them all, and what was done to one was done to another. The
// second and further ones are told apart by their place, moved a little to where the level has none of that kind: the
// same in every game, as the level is. Worked out once for an area.
uint64_t KeyOfSprite(uint32_t sprite) {
    const auto plain = [](uint32_t at) {
        uint64_t key = SpriteKey(g.area, Memory::Read16(at), Memory::Read16(at + 2), Memory::Read16(at + 4));
        const uint16_t type = static_cast<uint16_t>(key >> 32);
        if (type == 96 || type == 149) key |= Memory::Read8(at + 11) & 7u;   // (two centres in one place, 8-tower's: by their numbers)
        return key;
    };
    const uint32_t cd = Memory::Read32(kCdInstance);
    const uint32_t file = InMem(cd) && g.area <= 3 ? cd + 944u * g.area : 0;
    const uint32_t data = file != 0 ? Memory::Read32(file + 44) : 0;
    if (data != 0 && g.sameSpotOf != data && !g.oneKey) {
        g.sameSpotOf = data;
        g.sameSpot.clear();
        std::vector<uint32_t> all;
        std::unordered_set<uint32_t> seen;
        std::unordered_set<uint64_t> used;
        for (uint32_t zone = 0; zone < 64; ++zone) {
            const uint32_t count = Memory::Read32(file + zone * 4 + 432), list = Memory::Read32(file + zone * 4 + 176);
            if (count == 0 || count > 1000 || !InMem(list)) continue;
            for (uint32_t n = 0; n < count; ++n) if (seen.insert(list + 16 * n).second) all.push_back(list + 16 * n);
        }
        std::vector<uint32_t> more;
        for (const uint32_t at : all) if (!used.insert(plain(at)).second) more.push_back(at);
        for (const uint32_t at : more) {
            uint64_t key = plain(at);
            while ((key & 0xFFFFu) != 0xFFFFu && used.count(key) != 0) ++key;
            if (!used.insert(key).second) continue;
            g.sameSpot[at] = key;
        }
        if (!more.empty()) OLOG("online: %zu sprites of this area in the place of another of their kind: told apart\n", more.size());
    }
    const uint64_t key = plain(sprite);
    const auto it = g.sameSpot.find(sprite);
    return it != g.sameSpot.end() && (it->second >> 16) == (key >> 16) ? it->second : key;
}

// A course sprite about to be made: not if someone already took it for good.
extern "C" void Online_CreateSprite(CpuContext* ctx) {
    if (!g.active || !g.inCourse) { func_80068DE0(ctx); return; }
    const uint32_t sprite = ctx->gpr[4], flag = ctx->gpr[6];
    uint64_t key = 0;
    bool takeNow = false;
    if (InMem(sprite)) {
        if (const uint32_t table = ctx->gpr[5] - Memory::Read16(sprite) * 40u; InMem(table) && table != g.spriteTable) {
            OLOG("online: sprite table at %08X\n", table);
            g.spriteTable = table;
        }
        key = KeyOfSprite(sprite);
        const uint16_t type = static_cast<uint16_t>(key >> 32);
        if (type == kSpriteRedCoin || type == kSpriteRedRing) {
            // Always made; one another player took before it was made here is taken as it is.
            if (type == kSpriteRedRing) { takeNow = g.redRingOwed; g.redRingOwed = false; }
            else takeNow = g.redStarted && g.redTaken.count(key) != 0;
        } else if (g.killed.count(key) != 0) {
            if (g.bossKeys.count(key) != 0) OLOG("online: boss %012llX kept out (beaten)\n", static_cast<unsigned long long>(key));
            if (type == kSpriteCar) OLOG("online: clown car %012llX kept out\n", static_cast<unsigned long long>(key));
            ODBG("online: enemy %012llX kept out (t=%lld)\n", static_cast<unsigned long long>(key), WallMs());
            ctx->gpr[3] = 0;
            return;
        } else if (g.goneOff.count(key) != 0 && OthersInCourse()) {
            if (g.goneOffLogs++ < 60) {
                OLOG("online: enemy %012llX not made again: a player is still where it comes from\n", static_cast<unsigned long long>(key));
            }
            ctx->gpr[3] = 0;
            return;
        }
        if (type == kSpriteStarCoin) {   // one another player took (sprite x, y: course pixels, y down)
            const float sx = Memory::Read16(sprite + 2), sy = -static_cast<float>(Memory::Read16(sprite + 4));
            for (const auto& [tx, ty, ta] : g.starCoinsTakenAt) {
                if ((ta < 0 || ta == g.area) && std::fabs(tx - sx) < 160.0f && std::fabs(ty - sy) < 160.0f) {
                    g.killed.insert(key);
                    OLOG("online: star coin at %.0f,%.0f taken by another player: not made here\n", sx, sy);
                    ctx->gpr[3] = 0;
                    return;
                }
            }
        }
    }
    ++g.spriteDepth;
    func_80068DE0(ctx);
    --g.spriteDepth;
    const uint32_t actor = ctx->gpr[3];
    if (InRam(actor) && InRam(flag) && key != 0) {
        if (g_debug && Memory::Read8(actor + kActKind) == kKindEnemy && Profile(actor) != 401) {
            ODBG("online: enemy %012llX appears, profile %u (t=%lld)\n", static_cast<unsigned long long>(key), Profile(actor),
                 WallMs());
        }
        g.flagToKey[flag] = key;
        g.flagToActor[flag] = actor;
        g.goneOff.erase(key);   // (made again)
        if (Memory::Read8(actor + kActKind) == kKindEnemy && g.courseFrames > 240 && Profile(actor) != 401 &&
            NearScreen(RdF(actor + kActPos), RdF(actor + kActPos + 4), -16.0f) && g.popLogs++ < 60) {
            OLOG("online: enemy %012llX (profile %u) made in plain sight at %.0f,%.0f\n", static_cast<unsigned long long>(key),
                 Profile(actor), RdF(actor + kActPos), RdF(actor + kActPos + 4));
        }
        if (g.bossCheck.count(key) != 0) {
            OLOG("online: boss %012llX made again: actor %08X profile %u (frame %u)\n", static_cast<unsigned long long>(key),
                 actor, Profile(actor), g.courseFrames);
        }
        g.keyToFlag[key] = flag;
        if (static_cast<uint16_t>(key >> 32) == kSpriteRedRing) { g.redRing = actor; g.redRingFlag = flag; g.redRingGone = false; }
        if (takeNow) {
            g.touchActors[actor] = 600;
            if (static_cast<uint16_t>(key >> 32) == kSpriteRedRing) { g.redStarted = true; g.redRingHeard = std::max(1u, g.seq); }
            OLOG("online: red %s %012llX taken by another player: ours too\n",
                 static_cast<uint16_t>(key >> 32) == kSpriteRedRing ? "ring" : "coin", static_cast<unsigned long long>(key));
        }
    }
    if (g_debug && g.flagToKey.size() <= 6) {
        ODBG("online: sprite %u at %u,%u flag %08X -> actor %08X profile %u (actor flag ptr %08X)\n",
             InMem(sprite) ? Memory::Read16(sprite) : 0, InMem(sprite) ? Memory::Read16(sprite + 2) : 0,
             InMem(sprite) ? Memory::Read16(sprite + 4) : 0, flag, actor, Profile(actor),
             InRam(actor) ? Memory::Read32(actor + kActSpawnFlag) : 0);
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x80068DE0, Online_CreateSprite, "Online_CreateSprite_80068de0");

// A background tile changed by this player's game: tell the room.
extern "C" void Online_BgUnitChange(CpuContext* ctx) {
    if (g.sit.on && (ctx->gpr[6] & 0xFF) == 0 && TileKey(ctx->gpr[4], ctx->gpr[5]) == g.sit.tile) g.sit.now = ctx->gpr[7] & 0xFFFF;
    bool played = false;   // by the bounce of another player's hit played here: that player's game says it
    if (g.active && g.inCourse && !g.applyingRemote && !g.playedBounces.empty()) {
        played = Bouncing(g.playedBounces, TileKey(ctx->gpr[4], ctx->gpr[5]));
        for (const auto& [tile, bounce] : g.playedBounces) {
            if (bounce.actor == g.execActor && g.seq - bounce.seq < kBounceFrames && InRam(bounce.actor) &&
                Memory::Read32(bounce.actor) == bounce.id) played = true;
        }
        if (played && g.bounceLogs++ < 80) {
            OLOG("online: tile %u,%u -> %u by the bounce of another player's hit: not told\n", ctx->gpr[4] & 0xFFFF,
                 ctx->gpr[5] & 0xFFFF, ctx->gpr[7] & 0xFFFF);
        }
    }
    // (A donut block's: every game's own, see Online_DonutSet.)
    const bool donut = g.donutDepth > 0 || (InRam(g.execActor) && Profile(g.execActor) == kProfileDonut);
    if (g.active && g.inCourse && !g.applyingRemote && !played && !donut && g.courseFrames > 30) {
        Event e;
        e.type = kEvTile;
        e.course = g.course;
        e.a = (static_cast<uint32_t>(g.area) << 24) | ((ctx->gpr[6] & 0xFF) << 16);
        e.b = ((ctx->gpr[4] & 0xFFFF) << 16) | (ctx->gpr[5] & 0xFFFF);
        e.c = (ctx->gpr[7] & 0xFFFF) | (g.blockHitDepth > 0 ? kTileByBlockHit : 0u);
        g.tiles[(static_cast<uint64_t>(e.a) << 32) | e.b] = e;
        g.tileAt[(static_cast<uint64_t>(e.a) << 32) | e.b] = g.ownTileAt[(static_cast<uint64_t>(e.a) << 32) | e.b] = g.seq;
        ODBG("online: tile %u,%u layer %u -> %04X (from %08X, frame %u)\n", ctx->gpr[4] & 0xFFFF, ctx->gpr[5] & 0xFFFF,
             ctx->gpr[6] & 0xFF, ctx->gpr[7] & 0xFFFF, ctx->lr, g.courseFrames);
        OnlineClient::SendEvent(e);
        ++g.sentTiles;
    }
    if (!g.applyingRemote && g.blockHitDepth == 0 && (ctx->gpr[6] & 0xFF) == 0) {   // the bounce there is over
        const uint32_t tile = TileKey(ctx->gpr[4], ctx->gpr[5]);
        g.ownBounces.erase(tile);
        g.playedBounces.erase(tile);
    }
    func_80077860(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80077860, Online_BgUnitChange, "Online_BgUnitChange_80077860");

// A block of the background hit by this game (dBc_c::setHatenaBlockHit / setBreakBlockHit): the others
// play the same hit (see ApplyBlockHit). r3 the block manager, r4 the hit: +0 x, +4 -y (ints), +8, +12
// kind, +13, +14 the player who hit it, +15.
extern "C" void Online_BlockHit(CpuContext* ctx) {
    const uint32_t h = ctx->gpr[4];
    if (g.active && g.inCourse && !g.applyingRemote && !g.tearingDown && g.localSlot >= 0 && g.courseFrames > 30 &&
        InRam(h)) {
        Event e;
        e.type = kEvShot;   // live only, as fireballs (the server passes it on as one)
        e.course = g.course;
        e.a = (static_cast<uint32_t>(g.area) << 24) | (static_cast<uint32_t>(Memory::Read8(h + 12)) << 16) |
              (static_cast<uint32_t>(Memory::Read8(h + 15)) << 8) | Memory::Read8(h + 13);
        e.b = kBlockHitTag | Memory::Read8(h + 14);
        e.c = Memory::Read32(h);
        e.d = Memory::Read32(h + 4);
        e.e = Memory::Read32(h + 8);
        OnlineClient::SendEvent(e);
        ODBG("online: block hit at %d,%d kind %u by player %d\n", static_cast<int32_t>(e.c), static_cast<int32_t>(e.d),
             Memory::Read8(h + 12), static_cast<int8_t>(Memory::Read8(h + 14)));
    }
    if (InRam(h) && !g.applyingRemote) {
        g.hitTile = TileKey(Memory::Read32(h), 0u - Memory::Read32(h + 4));
        if (g.active && g.inCourse && !g.tearingDown && InRam(g.localPlayer) && Memory::Read8(h + 12) == kHitByPound &&
            Memory::Read8(h + 14) == Memory::Read8(g.localPlayer + kPyNumber)) {
            Game::Sit& sit = g.sit;
            if (!sit.on || sit.tile != g.hitTile) { sit = {}; sit.tile = g.hitTile; }
            sit.on = true;
            ++sit.hits;
            for (uint32_t i = 0; i < 16; ++i) sit.hit[i] = Memory::Read8(h + i);
        }
    }
    ++g.blockHitDepth;
    func_800883E0(ctx);
    --g.blockHitDepth;
}
REGISTER_NATIVE_FUNCTION_AS(0x800883E0, Online_BlockHit, "Online_BlockHit_800883e0");

// The course's players are made: add the puppets for the others.
// Newer's levels (NewerRes/LevelInfo.bin): each course (world, level slot) with the number Newer shows for
// it and its name. Towers, castles and the like show an icon, not a number: their slots (15, 25, 31,
// 38, 41...) are not 1-9, and are known by their shown number: 20 ghost house, 21-22 towers, 23 castle,
// 24 fortress, 25 Bowser's keep, 27 airship, 29 Yoshi's house, 36-38 houses, 39-42 switch palaces.
struct LevelEntry { uint8_t shown = 0; std::string name; };
const std::map<uint16_t, LevelEntry>& Levels() {
    static std::map<uint16_t, LevelEntry> levels;
    static bool loaded = false;
    if (loaded) return levels;
    loaded = true;
    const std::filesystem::path path = RuntimeConfigFile::ResolvedDvdRoot() / "files" / "NewerRes" / "LevelInfo.bin";
    std::vector<uint8_t> b;
#ifdef _WIN32
    std::FILE* in = _wfopen(path.c_str(), L"rb");
#else
    std::FILE* in = std::fopen(path.c_str(), "rb");
#endif
    if (in != nullptr) {
        uint8_t buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, in)) > 0) b.insert(b.end(), buf, buf + n);
        std::fclose(in);
    }
    auto be32 = [&](size_t o) -> uint32_t {
        return o + 4 <= b.size() ? (uint32_t{b[o]} << 24 | uint32_t{b[o + 1]} << 16 | uint32_t{b[o + 2]} << 8 | b[o + 3]) : 0;
    };
    const uint32_t sections = be32(4);
    for (uint32_t i = 0; i < sections && i < 64; ++i) {
        const uint32_t at = be32(8 + 4 * i), count = be32(at);
        for (uint32_t e = 0; e < count && e < 256; ++e) {
            const size_t o = at + 4 + 12 * e;
            if (o + 12 > b.size()) break;
            if (b[o] >= 98 || b[o + 1] >= 98) continue;   // a world's own entry (its name), not a course
            LevelEntry entry;
            entry.shown = b[o + 3];
            const uint32_t name = be32(o + 8);
            for (uint32_t c = 0; c < b[o + 4] && name + c < b.size(); ++c) {   // stored 0x30 lower
                entry.name += static_cast<char>(b[name + c] + 0x30);
            }
            levels[static_cast<uint16_t>(b[o] << 8 | b[o + 1])] = entry;
        }
    }
#ifndef NSMBW_NEWER_CODE
    // The disc's own game has no such list: its courses are the files Stage/WW-LL.arc. The picker offers those
    // played as courses of a world: LL 1-9 (the numbered ones), 21 the ghost house, 22 the tower, 24 the
    // castle, 38 the airship. (Not 20, Coin Battle's own courses; 26-29 Toad houses; 33-35 the map's enemy
    // courses and 36 the cannon, which are the map's to start; 40-42 the title, the opening, the ending.)
    // Without this the picker went through levels 1-9 of nine worlds, most of which the disc does not have
    // ("8-8": a course with nothing in it, the player dead as it starts).
    if (levels.empty()) {
        std::error_code ec;
        for (const auto& file : std::filesystem::directory_iterator(RuntimeConfigFile::ResolvedDvdRoot() / "files" / "Stage", ec)) {
            const std::string name = file.path().filename().string();
            if (name.size() != 9 || name[2] != '-' || name.compare(5, 4, ".arc") != 0) continue;
            if (!std::isdigit(static_cast<unsigned char>(name[0])) || !std::isdigit(static_cast<unsigned char>(name[1])) ||
                !std::isdigit(static_cast<unsigned char>(name[3])) || !std::isdigit(static_cast<unsigned char>(name[4]))) continue;
            const int world = (name[0] - '0') * 10 + (name[1] - '0'), number = (name[3] - '0') * 10 + (name[4] - '0');
            const int shown = number >= 1 && number <= 9 ? number : number == 21 ? 20 : number == 22 ? 21 : number == 24 ? 23 : number == 38 ? 27 : 0;
            if (world < 1 || world > 9 || shown == 0) continue;
            LevelEntry entry;
            entry.shown = static_cast<uint8_t>(shown);
            levels[static_cast<uint16_t>((world - 1) << 8 | (number - 1))] = entry;
        }
        std::string all;
        for (const auto& [c, l] : levels) all += (all.empty() ? "" : " ") + std::to_string((c >> 8) + 1) + "-" + std::to_string(l.shown);
        OLOG("online: %zu courses known from the disc's Stage folder (world-shown: 20 ghost house, 21 tower, 23 castle, 27 airship): %s\n", levels.size(), all.c_str());
        return levels;
    }
#endif
    OLOG("online: %zu levels known from %s\n", levels.size(), path.string().c_str());
    return levels;
}

const LevelEntry* LevelOf(uint16_t course) {
    const auto& levels = Levels();
    auto it = levels.find(course);
    return it == levels.end() ? nullptr : &it->second;
}

// "1-3", or "1-Tower" for one Newer shows with an icon.
std::string CourseLabel(uint16_t course) {
    char buf[48];
    const int world = (course >> 8) + 1;
    const LevelEntry* level = LevelOf(course);
    const int shown = level != nullptr ? level->shown : 0;
    const char* kind = shown == 20 ? "Ghost House" : (shown == 21 || shown == 22) ? "Tower" : shown == 23 ? "Castle"
                     : shown == 24 ? "Fortress" : shown == 25 ? "Keep" : shown == 27 ? "Airship" : shown == 29 ? "Yoshi House"
                     : (shown >= 36 && shown <= 38) ? "House" : (shown >= 39 && shown <= 42) ? "Switch Palace" : nullptr;
    if (kind != nullptr) std::snprintf(buf, sizeof buf, "%d-%s", world, kind);
    else if (shown != 0 && shown < 20) std::snprintf(buf, sizeof buf, "%d-%d", world, shown);
    else std::snprintf(buf, sizeof buf, "%d-%d", world, (course & 0xFF) + 1);
    return buf;
}

// Courses played alone online (see Levels): only the switch palaces (shown 39-42); every other level,
// towers and castles included, is played together. Their shown number, 0 for one played together.
// Also played alone: Newer's houses (music houses 36, Toad houses 37, challenge houses 38) and the
// disc's Toad houses (slots 26-32, none of them in Newer's list).
int SoloCourse(uint16_t course) {
    const LevelEntry* level = LevelOf(course);
    const int number = course & 0xFF;
    if (level == nullptr) return (number >= 25 && number <= 31) ? 100 + number : 0;
    const int n = level->shown;
    return (n >= 36 && n <= 42) ? n : 0;
}

// Never online: the title screen's and the opening's courses, the ending, the credits (slots 40 on:
// Newer's 1-40 "Bad File Titlescreen", 2-41 "Opening Scene", 7-41, 8-41...).
// Nor any course Newer lists with no number shown (0): its title screens' backdrops (1-10 "File Clean
// Titlescreen", 1-11 "Yoshi Island Titlescreen", 2-11, 3-8... 5-11 "Warp Zone Titlescreen").
bool NotACourse(uint16_t course) {
    if ((course & 0xFF) >= 39) return true;
    const LevelEntry* level = LevelOf(course);
    return level != nullptr && level->shown == 0;
}

// The picker offers what is played together.
bool PickerCourse(uint16_t course) {
    return !NotACourse(course) && SoloCourse(course) == 0;
}

// The course picker (F5 world, F6 level): the courses Newer has, in the order it shows them.
uint16_t NextCourse(uint16_t from, bool nextWorld) {
    const auto& levels = Levels();
    if (levels.empty()) {   // as before: levels 1-9
        int world = from >> 8, level = from & 0xFF;
        if (nextWorld) world = (world + 1) % 9; else level = (level + 1) % 9;
        return static_cast<uint16_t>((world << 8) | level);
    }
    int world = from >> 8;
    if (nextWorld) {
        for (int step = 1; step <= 16; ++step) {
            const int w = (world + step) % 16;
            std::vector<std::pair<int, uint16_t>> in;
            for (const auto& [c, l] : levels) if ((c >> 8) == w && PickerCourse(c)) in.emplace_back(l.shown, c);
            if (!in.empty()) return std::min_element(in.begin(), in.end())->second;
        }
        return from;
    }
    std::vector<std::pair<int, uint16_t>> in;
    for (const auto& [c, l] : levels) if ((c >> 8) == world && PickerCourse(c)) in.emplace_back(l.shown, c);
    if (in.empty()) return from;
    std::sort(in.begin(), in.end());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i].second == from) return in[(i + 1) % in.size()].second;
    }
    return in.front().second;
}

// ---- auto-scrolling courses: coming (back) in while others play on ----
// Into a course whose auto-scroll is well under way for another player here, our player starts where that
// one is, not at the entrance (the others long gone, behind a screen that scrolls on its own): the stage is
// made for their area and zone, its start is their place, and the scroll goes on from where theirs is (its
// settings too: the sprite that sets them may be far behind). Our player is kept on them until its entrance
// is over, then let go, on the ground when they are soon.
constexpr uint32_t kAutoBase = 0x90000u;   // dBg_c: the scroll's fields are from here
constexpr uint16_t kJoinMinRan = 180;      // frames of scrolling: less, everyone is only just coming in

void ReadAutoScroll(PlayerState& s) {
    s.stageFrames = Memory::Read32(kStageFrames);
    const uint32_t gm = Memory::Read32(kBgGmInstance), stage = Memory::Read32(kStageInstance);
    if (!InMem(gm) || !InRam(stage)) return;
    const uint32_t b = gm + kAutoBase;
    s.zone = Memory::Read8(stage + 0x120F);
    const bool on = Memory::Read8(b + 198) != 0;
    if (on && g.autoRan < 0xFFFF) ++g.autoRan;
    s.autoRan = g.autoRan;
    s.autoFlags = on ? kAutoOn : 0;
    if (WeAreOnGround()) s.autoFlags |= kAutoOnGround;
    if ((Memory::Read32(kPlayersInDemo) & 1u) != 0) s.autoFlags |= kAutoBusy;
    if (g.join.Placing()) s.autoFlags |= kAutoPlacing;
    for (int i = 0; i < 5; ++i) s.autoSet[i] = Memory::Read8(b + 192 + i);
    s.autoNode = static_cast<int16_t>(Memory::Read32(b + 236));
    s.autoLoops = static_cast<int16_t>(Memory::Read32(b + 240));
    s.autoAngle[0] = static_cast<int16_t>(Memory::Read16(b + 248));
    s.autoAngle[1] = static_cast<int16_t>(Memory::Read16(b + 250));
    s.autoPos[0] = RdF(b + 172);
    s.autoPos[1] = RdF(b + 176);
    s.autoSpeed = RdF(b + 184);
}

void WriteAutoScroll(const PlayerState& s) {
    const uint32_t gm = Memory::Read32(kBgGmInstance);
    if (!InMem(gm) || s.autoNode < 0 || s.autoLoops < 0) return;
    if (!std::isfinite(s.autoPos[0]) || !std::isfinite(s.autoPos[1]) || !std::isfinite(s.autoSpeed)) return;
    const uint32_t b = gm + kAutoBase;
    for (int i = 0; i < 5; ++i) Memory::Write8(b + 192 + i, s.autoSet[i]);
    Memory::Write32(b + 236, static_cast<uint32_t>(s.autoNode));
    Memory::Write32(b + 240, static_cast<uint32_t>(s.autoLoops));
    Memory::Write16(b + 248, static_cast<uint16_t>(s.autoAngle[0]));
    Memory::Write16(b + 250, static_cast<uint16_t>(s.autoAngle[1]));
    Memory::WriteFloat32(b + 172, s.autoPos[0]);
    Memory::WriteFloat32(b + 176, s.autoPos[1]);
    Memory::WriteFloat32(b + 184, s.autoSpeed);
    Memory::Write8(b + 253, 0);   // (not looked up again from the screen's place: the point is theirs)
    Memory::Write8(b + 198, (s.autoFlags & kAutoOn) != 0 ? 1 : 0);
}

// The player to start at: scrolling, in this course, alive; one on the ground before one in the air, one
// free to move before one in a pipe or growing. area: only there (-1 any).
int JoinPick(const OnlineClient::View& view, uint16_t course, int area) {
    int best = -1, bestScore = -1;
    for (int i = 0; i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& p = view.peers[i];
        if (i == view.localSlot || !p.connected || p.samples == 0) continue;
        if (OnlineClient::NowMs() - p.recent[0].arrivedMs > 3000.0) continue;
        const PlayerState& s = p.recent[0].state;
        if (s.course != course || (area >= 0 && s.area != area) || s.area > 3 || s.autoRan < kJoinMinRan) continue;
        if ((s.flags & kPsVisible) == 0 || (s.flags & (kPsDead | kPsGoal)) != 0) continue;
        if (!std::isfinite(s.pos[0]) || !std::isfinite(s.pos[1])) continue;
        const int score = ((s.autoFlags & kAutoOnGround) != 0 ? 2 : 0) + ((s.autoFlags & kAutoBusy) == 0 ? 1 : 0);
        if (score > bestScore) { bestScore = score; best = i; }
    }
    return best;
}

#ifndef NSMBW_NEWER_CODE
// The disc's own game, its last castle (8-Castle, Stage/08-24.arc): the area of Bowser's room and the run from him
// after it is the course's fourth. Coming into the course while a player is in there (joining late, or back
// after a death), ours starts at that player, not at the castle's start or its midway flag with the fight
// far away behind the boss door: the player to start at, or -1 (nobody is in there).
constexpr uint16_t kPlainBowserCourse = (7 << 8) | 23;
constexpr uint8_t kPlainBowserArea = 3;
int PlainBowserPick(const OnlineClient::View& view, uint16_t course) {
    if (course != kPlainBowserCourse) return -1;
    int best = -1, bestScore = -1;
    for (int i = 0; i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& p = view.peers[i];
        if (i == view.localSlot || !p.connected || p.samples == 0) continue;
        if (OnlineClient::NowMs() - p.recent[0].arrivedMs > 3000.0) continue;
        const PlayerState& s = p.recent[0].state;
        if (s.course != course || s.area != kPlainBowserArea) continue;
        if ((s.flags & kPsVisible) == 0 || (s.flags & (kPsDead | kPsGoal)) != 0) continue;
        if (!std::isfinite(s.pos[0]) || !std::isfinite(s.pos[1])) continue;
        const int score = ((s.autoFlags & kAutoOnGround) != 0 ? 2 : 0) + ((s.autoFlags & kAutoBusy) == 0 ? 1 : 0);
        if (score > bestScore) { bestScore = score; best = i; }
    }
    return best;
}
#endif

// A zone of the course just loaded with clown cars for the players in it (sprite 13; whichever course). (Not the whole
// area: Bowser's bridge is in the one of the clown cars.)
bool AreaHasCars(uint32_t area, uint32_t zone) {
    const uint32_t cd = Memory::Read32(kCdInstance);
    if (!InMem(cd) || area > 3) return false;
    const uint32_t file = cd + 944u * area;
    if (Memory::Read32(file + 44) == 0 || zone >= 64) return false;
    const uint32_t sprites = Memory::Read32(file + zone * 4 + 432), at = Memory::Read32(file + zone * 4 + 176);
    if (sprites == 0 || sprites > 1000 || !InMem(at)) return false;
    for (uint32_t n = 0; n < sprites; ++n) if (Memory::Read16(at + 16 * n) == 13) return true;
    return false;
}

// dScStage_c, as it is made, working out its world, course, area (+0x120E), zone, layer and entrance
// (+0x1211): before anything of the course is.
extern "C" void func_80926110(CpuContext* ctx);
extern "C" void Online_StageSetPlace(CpuContext* ctx) {
    const uint32_t stage = ctx->gpr[3];
    func_80926110(ctx);
    g.join = Game::Join();
    // Started by the room, everyone ready: from the course's start, whoever is seen where (a player still in their last
    // go at this course, its auto-scroll running, had us start in the middle of it; and they us).
    if (!g.active || g.coop || g.offline || g.inCourse || !g.viaCourseIn || !InRam(stage)) return;
    if (Memory::Read32(kStageGameMode) == kGameModeTitleReplay) return;
    const uint16_t course = static_cast<uint16_t>((Memory::Read8(stage + 0x120C) << 8) | Memory::Read8(stage + 0x120D));
    if (NotACourse(course) || SoloCourse(course) != 0) return;
    const bool roomStart = g.roomStart;
    g.roomStart = false;
    if (roomStart && g.startArea == 0 && g.startEntrance == 0) {
        OLOG("online: the room's start of %d-%d: from the course's start\n", (course >> 8) + 1, (course & 0xFF) + 1);
        return;
    }
    OnlineClient::View view;
    OnlineClient::GetView(view);
    int slot = JoinPick(view, course, -1);
#ifndef NSMBW_NEWER_CODE
    if (slot < 0) {
        slot = PlainBowserPick(view, course);
        if (slot >= 0) OLOG("online: player %d is in Bowser's room: we start there with them\n", slot + 1);
    }
#endif
    const bool scrolls = slot >= 0;
    if (slot < 0) {   // (where the clown cars are, in theirs yet or not, the scroll still to start: with them all the same)
        for (int i = 0; i < kMaxPlayers && slot < 0; ++i) {
            const OnlineClient::PeerView& p = view.peers[i];
            if (i == view.localSlot || !p.connected || p.samples == 0 || OnlineClient::NowMs() - p.recent[0].arrivedMs > 3000.0) continue;
            const PlayerState& st = p.recent[0].state;
            if (st.course == course && st.area <= 3 && (st.flags & (kPsDead | kPsGoal)) == 0 &&
                ((st.layer & kLayerCar) != 0 || AreaHasCars(st.area, st.zone))) slot = i;
        }
    }
    if (slot < 0) return;
    const PlayerState& s = view.peers[slot].recent[0].state;
    const uint32_t cd = Memory::Read32(kCdInstance);
    if (!InMem(cd)) return;
    const uint32_t file = cd + 944u * s.area;
    const uint32_t list = Memory::Read32(file + 32), count = Memory::Read32(file + 144);
    if (Memory::Read32(file + 44) == 0 || !InMem(list) || count == 0 || count > 255) return;
    // Where they fly clown cars, ours waits by the entrance there: in by that one, and into it (JoinFollow).
    for (uint32_t zone = 0; zone < 64 && !g.join.car; ++zone) {
        if (zone != s.zone) continue;
        const uint32_t sprites = Memory::Read32(file + zone * 4 + 432), at = Memory::Read32(file + zone * 4 + 176);
        if (sprites == 0 || sprites > 1000 || !InMem(at)) continue;
        for (uint32_t n = 0; n < sprites; ++n) {
            const uint32_t sprite = at + 16 * n;
            if (Memory::Read16(sprite) != 13 || (Memory::Read32(sprite + 8) & 0xF) != 1) continue;
            const float cx = static_cast<float>(Memory::Read16(sprite + 2)), cy = static_cast<float>(Memory::Read16(sprite + 4));
            uint32_t best = 0;
            float bestD = 1e30f;
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t e = list + 20 * i;
                const float dx = static_cast<float>(Memory::Read16(e)) - cx, dy = static_cast<float>(Memory::Read16(e + 2)) - cy;
                if (dx * dx + dy * dy < bestD) { bestD = dx * dx + dy * dy; best = e; }
            }
            if (best == 0) break;
            Memory::Write8(stage + 0x120E, s.area);
            Memory::Write8(stage + 0x120F, Memory::Read8(best + 13));
            Memory::Write8(stage + 0x1210, Memory::Read8(best + 14) & kLayerBits);
            Memory::Write8(stage + 0x1211, Memory::Read8(best + 8));
            g.join.car = true;
            g.join.slot = slot;
            g.join.area = s.area;
            OLOG("online: player %d is where the clown cars are: we come in by ours (area %u, entrance %u)\n", slot + 1, s.area + 1, Memory::Read8(best + 8));
            break;
        }
    }
    if (g.join.car || !scrolls) return;
    if (s.area != Memory::Read8(stage + 0x120E)) {   // (another area: an entrance of its own, the nearest)
        int best = -1;
        float bestD = 1e30f;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t e = list + 20 * i;
            const float dx = static_cast<float>(Memory::Read16(e)) - s.pos[0];
            const float dy = -static_cast<float>(Memory::Read16(e + 2)) - s.pos[1];
            if (dx * dx + dy * dy < bestD) { bestD = dx * dx + dy * dy; best = Memory::Read8(e + 8); }
        }
        if (best < 0) return;
        Memory::Write8(stage + 0x120E, s.area);
        Memory::Write8(stage + 0x1211, static_cast<uint8_t>(best));
    }
    Memory::Write8(stage + 0x120F, s.zone);
    Memory::Write8(stage + 0x1210, s.layer & kLayerBits);
    g.join.making = true;
    g.join.slot = slot;
    g.join.area = s.area;
    g.join.x = s.pos[0];
    g.join.y = s.pos[1];
    OLOG("online: auto-scroll under way: we start at player %d, %.0f,%.0f (area %u, zone %u, %s), scroll at %.0f,%.0f point %d\n",
         slot + 1, s.pos[0], s.pos[1], s.area + 1, s.zone, (s.autoFlags & kAutoOnGround) != 0 ? "on the ground" : "in the air",
         s.autoPos[0], s.autoPos[1], s.autoNode);
}
REGISTER_NATIVE_FUNCTION_AS(0x80926110, Online_StageSetPlace, "Online_StageSetPlace_80926110");

// daPyMng_c::getPlayerSetPos(out, area, entrance): the camera's first place and the player's.
extern "C" void func_8005ED90(CpuContext* ctx);
extern "C" void Online_GetPlayerSetPos(CpuContext* ctx) {
    const uint32_t out = ctx->gpr[3];
    func_8005ED90(ctx);
    if (!g.join.making || !InMem(out)) return;
    Memory::WriteFloat32(out, g.join.x);
    Memory::WriteFloat32(out + 4, g.join.y);
}
REGISTER_NATIVE_FUNCTION_AS(0x8005ED90, Online_GetPlayerSetPos, "Online_GetPlayerSetPos_8005ed90");

// daPyMng_c::getPlayerCreateAction: the entrance's kind (a pipe, a door, ...): standing there, for us.
extern "C" void func_8005EE90(CpuContext* ctx);
extern "C" void Online_GetPlayerCreateAction(CpuContext* ctx) {
    func_8005EE90(ctx);
    if (g.join.making) ctx->gpr[3] = 0;
}
REGISTER_NATIVE_FUNCTION_AS(0x8005EE90, Online_GetPlayerCreateAction, "Online_GetPlayerCreateAction_8005ee90");

// The players are made: from here on, kept on that player (JoinFollow).
// daJrClownForPlayer_c, touched by a player (r3: the car, r4: who): that one gets in. Not a stand-in: its player is
// in a car of their own, or not, in their game.
extern "C" void func_80810320(CpuContext* ctx);
extern "C" void Online_CarTouched(CpuContext* ctx) {
    if (g.active && g.inCourse && !g.coop && (Memory::Read32(ctx->gpr[3] + 4) & 0xF) > 1) return;   // another player's
    if (g.active && g.inCourse && !g.coop && ctx->gpr[4] != g.localPlayer) {
        for (int i = 1; i < kMaxPlayers; ++i) if (g.puppets[i].actor != 0 && g.puppets[i].actor == ctx->gpr[4]) return;
    }
    func_80810320(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80810320, Online_CarTouched, "Online_CarTouched_80810320");

void JoinMade() {
    if (!g.join.making && !g.join.car) return;
    g.join.making = false;
    if (g.join.area != g.area) return;
    g.join.following = true;
}

// Where the level has the clown car of a player (by server slot; each keeps where it was made, +1872).
float CarHomeX(int slot) {
    const uint32_t car = CarOf(slot < 0 ? 0 : slot % 4);
    return car != 0 ? RdF(car + 1872) : NAN;
}
// As in couch co-op, each player drops into a car of their own, side by side: in each game ours is the first car,
// so it (and our player over it) is moved to the place of the one with our number, once, as the area starts.
void PlaceOurCar() {
    if (g.join.carPlaced || g.localSlot < 0) return;
    if (g.courseFrames > 60) { g.join.carPlaced = true; return; }
    const uint32_t car = CarOf(0);
    if (car == 0 || !InRam(g.localPlayer) || Memory::Read32(car + kCarRider) != 0) return;
    const float to = CarHomeX(g.localSlot), from = RdF(car + 1872);
    if (!std::isfinite(to) || !std::isfinite(from)) return;
    g.join.carPlaced = true;
    const float dx = to - from;
    if (std::fabs(dx) < 1.0f || std::fabs(dx) > 400.0f) return;
    // (The one there changes places with it: two in the very same spot push each other off by no number, and hang.)
    const uint32_t other = CarOf(g.localSlot % 4);
    Memory::WriteFloat32(other + kActPos, RdF(other + kActPos) - dx);
    Memory::WriteFloat32(car + kActPos, RdF(car + kActPos) + dx);
    if (std::fabs(RdF(g.localPlayer + kActPos) - from) < 100.0f) {
        Memory::WriteFloat32(g.localPlayer + kActPos, RdF(g.localPlayer + kActPos) + dx);
    }
    OLOG("online: our clown car is at place %d of the row (%.0f, not %.0f; our player at %.0f)\n", g.localSlot % 4 + 1, to, from,
         RdF(g.localPlayer + kActPos));
}
// The car has run: its seat (dEnJrClownBase_c::getCockpitMtx) is by it, and turned some way. Sat in before that, our
// player's place came out as no number, and the game hung.
bool SeatIsGood(uint32_t car) {
    GuestCall seat;
    const uint32_t at = seat.Scratch(0);
    seat.c->gpr[3] = at;
    seat.c->gpr[4] = car;
    seat.Run(0x800A42B0u);
    for (int row = 0; row < 3; ++row) {
        float len = 0.0f;
        for (int k = 0; k < 3; ++k) { const float v = RdF(at + 16 * row + 4 * k); len += v * v; }
        if (!std::isfinite(len) || len < 0.2f) return false;
    }
    const float x = RdF(at + 12), y = RdF(at + 28);
    const bool good = std::isfinite(x) && std::isfinite(y) && std::fabs(x - RdF(car + kActPos)) < 64.0f && std::fabs(y - RdF(car + kActPos + 4)) < 64.0f;
    if (good) OLOG("online: our clown car's seat is at %.0f,%.0f, the car at %.0f,%.0f, stops %02X %02X\n", x, y, RdF(car + kActPos),
                   RdF(car + kActPos + 4), Memory::Read8(kSceneStopNow), Memory::Read8(car + 912));
    return good;
}
// Coming in by our car and still beside it: the intro is not run on till we sit in it (the screen would leave us).
uint32_t IntroTarget();
bool WaitsForSeat() {
    if (!g.join.car || !g.join.following || (Memory::Read32(kPlayersInDemo) & 1u) != 0 || g.courseFrames < 10) return false;
    const uint32_t car = CarOf(0);
    return car != 0 && Memory::Read32(car + kCarRider) != g.localPlayer;
}

// Dropping in at the start, a player pushed or steered aside landed beside their car, and was left behind by the screen:
// put in it once they are down there.
void SeatAtStart() {
    if (g.join.carHad || g.join.car || g.join.following || g.courseFrames < 90 || g.courseFrames > 900 || g.localDead) return;
    const uint32_t me = g.localPlayer, car = CarOf(0);
    if (car == 0 || !InRam(me)) return;
    const uint32_t rider = Memory::Read32(car + kCarRider);
    if (rider != 0) { g.join.carHad = rider == me; return; }
    if ((Memory::Read32(kPlayersInDemo) & 1u) != 0 || g.courseFrames % 5 != 0) return;
    if (std::fabs(RdF(car + kActPos) - RdF(me + kActPos)) > 400.0f || RdF(me + kActPos + 4) > RdF(car + kActPos + 4) + 4.0f || !SeatIsGood(car)) return;
    OLOG("online: beside our clown car (%.0f,%.0f): put in it\n", RdF(me + kActPos), RdF(me + kActPos + 4));
    Memory::WriteFloat32(me + kActPos, RdF(car + kActPos));
    Memory::WriteFloat32(me + kActPos + 4, RdF(car + kActPos + 4) + 8.0f);
    GuestCall sit;
    sit.c->gpr[3] = car;
    sit.c->gpr[4] = me;
    sit.Run(0x80810D80u);
}

// Coming in where the others fly clown cars: into ours first, the boss's intro over; then it goes, with us in it,
// to where theirs is, and the scroll with it.
void JoinByCar(const OnlineClient::View& view) {
    const uint32_t me = g.localPlayer, car = CarOf(0);
    if (car == 0) {
        if (g.courseFrames > 240) g.join.following = false;
        return;
    }
    const auto done = [&](const char* how) {
        g.join.following = false;
        g.join.after = 60;
        if (Memory::Read32(me + kPyNoDamage) < 300) Memory::Write32(me + kPyNoDamage, 300);
        OLOG("online: in our clown car at %.0f,%.0f after %u frames (%s)\n", RdF(car + kActPos), RdF(car + kActPos + 4), g.join.frames, how);
    };
    const bool entering = (Memory::Read32(kPlayersInDemo) & 1u) != 0 || g.courseFrames < 10;
    if (Memory::Read32(car + kCarRider) != me) {
        // Not dropped into it by the entrance: seated, as by touching it.
        if (entering || Memory::Read32(car + kCarRider) != 0 || g.join.frames % 5 != 0 || !SeatIsGood(car)) return;
        Memory::WriteFloat32(me + kActPos, RdF(car + kActPos));
        Memory::WriteFloat32(me + kActPos + 4, RdF(car + kActPos + 4) + 8.0f);
        GuestCall sit;
        sit.c->gpr[3] = car;
        sit.c->gpr[4] = me;
        sit.Run(0x80810D80u);
        return;
    }
    if (entering) return;
    if (g.introPhase == 1) {   // theirs still on too, ours as far (run on, if it was behind): in it together, each from their place
        const uint32_t target = IntroTarget();
        if (target == 0xFFFFFFFFu || target > g.introFrames + 8) return;
        // (well into it, they have flown on from there: beside them)
        if (g.aheadFrames < 60) { done("the boss's intro is still on"); return; }
    }
    if (g.join.slot < 0) { done("nobody to go to"); return; }
    const OnlineClient::PeerView& p = view.peers[g.join.slot];
    const PlayerState& s = p.recent[0].state;
    if (s.autoRan == 0) { done("the scroll is still to start"); return; }
    // (till the screen has caught up with theirs)
    const Game::SlotScreen& scr = g.slotScreen[g.join.slot];
    const uint32_t screen = Memory::Read32(kBgParameter);
    const bool level = !scr.here || !(scr.cam[2] > 1.0f) || !InRam(screen) || std::fabs(RdF(screen + 0x38) - scr.cam[0]) < 24.0f;
    if ((s.autoFlags & kAutoOn) == 0 || s.autoLoops >= 999) {   // (999: over, dBg_c::calcAutoScroll) stopped there (Bowser is on his way out): ours runs, held at that point, till it is there
        PlayerState at = s;
        if (!level && g.join.ready < 148) {
            at.autoFlags |= kAutoOn;
            at.autoLoops = 0;
        }
        g.join.seq = s.autoSeq;
        WriteAutoScroll(at);
        g.autoRan = std::max(g.autoRan, s.autoRan);
    } else if (s.autoSeq != g.join.seq) {
        g.join.seq = s.autoSeq;
        WriteAutoScroll(s);
        g.autoRan = std::max(g.autoRan, s.autoRan);
    }
    Pose pose;
    if (!PeerPose(p, OnlineClient::NowMs(), pose) || pose.s.area != g.area) return;
    // (beside them, as far as our cars' places are apart, and on the screen; not in the same spot)
    float beside = CarHomeX(g.localSlot) - CarHomeX(g.join.slot);
    if (!std::isfinite(beside) || std::fabs(beside) > 400.0f) beside = 0.0f;
    if (const uint32_t param = Memory::Read32(kBgParameter); InRam(param) && pose.s.pos[0] + beside < RdF(param + 0x38) + 40.0f) beside = std::fabs(beside);
    const float dx = pose.s.pos[0] + beside - RdF(me + kActPos), dy = pose.s.pos[1] - RdF(me + kActPos + 4);
    for (const uint32_t a : {car, me}) {
        Memory::WriteFloat32(a + kActPos, RdF(a + kActPos) + dx);
        Memory::WriteFloat32(a + kActPos + 4, RdF(a + kActPos + 4) + dy);
        Memory::WriteFloat32(a + kActSpeed, 0.0f);
        Memory::WriteFloat32(a + kActSpeed + 4, 0.0f);
    }
    if (++g.join.ready > (level ? 20 : 150)) done(level ? "beside another player" : "beside another player; the screen is not");
}

// Testing (trace=8): all the clown cars there are, each half a second.
void TraceCars() {
    std::string line;
    for (int i = 0; i < 4; ++i) {
        const uint32_t car = CarOf(i);
        if (car == 0) continue;
        const uint32_t rider = Memory::Read32(car + kCarRider);
        char part[160];
        std::snprintf(part, sizeof part, " | %d %.0f,%.0f %s seen %u rider %d%s", i + 1, RdF(car + kActPos), RdF(car + kActPos + 4),
                      StateName(EnemyState(car)).c_str() + 28, Memory::Read8(car + 292), rider == 0 ? 0 : 1,
                      Memory::Read8(car + kEnDead) != 0 ? " DEAD" : "");
        line += part;
    }
    if (const uint32_t gm = Memory::Read32(kBgGmInstance), bg = Memory::Read32(kBgParameter); InMem(gm) && InRam(bg)) {
        const uint32_t b = gm + kAutoBase;
        OLOG("online: scroll %u on %u set %u %u %u %u %u node %d loops %d point %.0f,%.0f speed %.2f 253 %u | screen %.0f before shaking %.0f own %.0f stop %u back %.0f\n",
             g.courseFrames, Memory::Read8(b + 198), Memory::Read8(b + 192), Memory::Read8(b + 193), Memory::Read8(b + 194), Memory::Read8(b + 195),
             Memory::Read8(b + 196), static_cast<int>(Memory::Read32(b + 236)), static_cast<int>(Memory::Read32(b + 240)), RdF(b + 172), RdF(b + 176),
             RdF(b + 184), Memory::Read8(b + 253), RdF(bg + 0x38), RdF(bg + 96), RdF(b + 56), Memory::Read8(b + 199),
             InRam(g.localPlayer) ? RdF(g.localPlayer + kPyScrollPos) : 0.0f);
    }
    const uint32_t me = g.localPlayer;
    OLOG("online: cars %u%s | us %.0f,%.0f power %u\n", g.courseFrames, line.c_str(), InRam(me) ? RdF(me + kActPos) : 0.0f,
         InRam(me) ? RdF(me + kActPos + 4) : 0.0f, InRam(me) ? Memory::Read32(me + kPyPowerup) : 0);
}

// Two cars that touch are thrown apart by how fast each was going (0x8080FB70, once for the two of them). Online each
// game has it with its own car and the stand-in's, which has its player's told speed for it. The throw meant for the
// other player's car goes to their game: there, a moment earlier or later, the two may have missed each other. If they
// met there too, that game has done its own, and theirs is not done over again.
void SendPlayerAct(int puppet, uint32_t what, uint32_t c, uint32_t d);
constexpr uint32_t kCarThrown = 3368;   // u8 dEnJrClownBase_c: thrown (setBoundSpeed) this frame
void CarBumps() {
    if (!g.carBumps || OurCarSeat() == 0) return;
    for (int i = 1; i < 4; ++i) {
        const uint32_t car = CarOf(i);
        if (car == 0 || Memory::Read8(car + kCarThrown) == 0) continue;
        Memory::Write8(car + kCarThrown, 0);
        if ((g.carSeated & (1u << i)) == 0) continue;
        const bool fresh = g.carBumpAt[i] == 0 || g.seq - g.carBumpAt[i] > 12;
        g.carBumpAt[i] = g.seq;
        const float x = RdF(car + kActSpeed), y = RdF(car + kActSpeed + 4);
        if (!fresh || !std::isfinite(x) || !std::isfinite(y)) continue;
        uint32_t c, d;
        std::memcpy(&c, &x, 4);
        std::memcpy(&d, &y, 4);
        SendPlayerAct(i, kActCarBump, c, d);
        OLOG("online: cars %u: hit player %d's car: ours thrown %.2f,%.2f, theirs %.2f,%.2f\n", g.courseFrames, ServerSlotOfPuppet(i) + 1,
             RdF(OurCarSeat() + kActSpeed), RdF(OurCarSeat() + kActSpeed + 4), x, y);
    }
}
void CarBumped(int puppet, float x, float y) {
    const uint32_t car = OurCarSeat();
    if (g.aheadRun || (g.join.car && g.join.following)) return;   // (still being put beside the others)
    if (car == 0 || puppet < 1 || puppet >= kMaxPlayers || g.localDead || !std::isfinite(x) || !std::isfinite(y)) return;
    const bool had = g.carBumpAt[puppet] != 0 && g.seq - g.carBumpAt[puppet] <= 24;
    OLOG("online: cars %u: their game has our cars hit, ours thrown %.2f,%.2f%s\n", g.courseFrames, x, y, had ? " (had it here)" : "");
    if (had) return;
    g.carBumpAt[puppet] = g.seq;
    GuestCall hit;
    const uint32_t v = hit.Scratch(0);
    Memory::WriteFloat32(v, std::clamp(x, -8.0f, 8.0f));
    Memory::WriteFloat32(v + 4, std::clamp(y, -8.0f, 8.0f));
    hit.c->gpr[3] = car;
    hit.c->gpr[4] = v;
    hit.Run(0x80810D60u);   // daJrClownForPlayer_c's setBoundSpeed
}

// The others' cars, where their players are: theirs fly in their own games.
void SeeToCars(const OnlineClient::View& view) {
    if (g.traceProfile == 8 && g.courseFrames % 30 == 0) TraceCars();
    CarBumps();
    if (g.traceProfile == 8 && (g.autopilot == 13 || g.autopilot == 16) && g.courseFrames % 2 == 0) {   // testing: every move of the two
        const uint32_t a = CarOf(0), b = CarOf(1);
        if (a != 0 && b != 0) OLOG("online: bump %u %lld %.2f %.2f %.2f %.2f\n", g.courseFrames, WallMs(), RdF(a + kActPos), RdF(a + kActPos + 4), RdF(b + kActPos), RdF(b + kActPos + 4));
    }
    if (g.startPower >= 0 && g.courseFrames == 40) GameplayOptions::GivePowerUp(g.startPower);
    // (Dying, our player falls out of it, still its rider: that is no seat.)
    if (const uint32_t car = OurCarSeat(); car != 0 && !g.localDead && std::fabs(RdF(car + kActPos) - RdF(g.localPlayer + kActPos)) < 12.0f &&
                                           std::fabs(RdF(car + kActPos + 4) - RdF(g.localPlayer + kActPos + 4)) < 12.0f) {
        g.carOff[0] = RdF(car + kActPos) - RdF(g.localPlayer + kActPos);
        g.carOff[1] = RdF(car + kActPos + 4) - RdF(g.localPlayer + kActPos + 4);
        if (!g.carOffKnown) OLOG("online: in our clown car: it is %.1f,%.1f from us\n", g.carOff[0], g.carOff[1]);
        g.carOffKnown = true;
        g.carZ = RdF(car + kActPos + 8);
    }
    // As in couch co-op: a player's car waits in its place in the row till they sit in it; when they are gone from it
    // (dead, on their way back in) it stays, empty, going along with the screen. No player, no car: out of sight, and
    // out of the way (an unseen one was in ours', and stopped our shots).
    const uint32_t bg = Memory::Read32(kBgParameter);
    for (int i = 1; i < 4; ++i) {
        const uint32_t car = CarOf(i);
        if (car == 0) continue;
        const int slot = ServerSlotOfPuppet(i);
        const bool there = slot >= 0 && view.peers[slot].connected && view.peers[slot].samples > 0;
        const PlayerState* st = there ? &view.peers[slot].recent[0].state : nullptr;
        const bool here = there && st->course == g.course && st->area == g.area;
        Game::EmptyCar& empty = g.emptyCar[i];
        const bool leftIt = empty.slot == slot && slot >= 0 && there && (here || st->course == kNoCourse || (st->flags & kPsDead) != 0);
        if (!leftIt) empty.slot = -1;
        if (leftIt && InRam(bg)) {
            const float w = RdF(bg + 0x40), h = RdF(bg + 0x44);
            Memory::Write8(car + 292, 1);
            Memory::WriteFloat32(car + kActPos, RdF(bg + 0x38) + std::clamp(empty.x, 40.0f, std::max(40.0f, w - 40.0f)));
            Memory::WriteFloat32(car + kActPos + 4, RdF(bg + 0x3C) - std::clamp(empty.y, 40.0f, std::max(40.0f, h - 24.0f)) +
                                                        2.0f * std::sin(static_cast<float>(g.courseFrames % 120) * 0.05236f));
            Memory::Write32(car + 1852, g.carProp[0]);
            Memory::Write32(car + 1856, g.carProp[1]);
        } else if (here && (g.carsShown & (1u << i)) == 0 && std::isfinite(CarHomeX(slot))) {
            Memory::Write8(car + 292, 1);
            Memory::WriteFloat32(car + kActPos, CarHomeX(slot));
            Memory::WriteFloat32(car + kActPos + 4, RdF(car + 1876));
        } else {
            Memory::Write8(car + 292, 0);
            Memory::WriteFloat32(car + kActPos, RdF(car + 1872));
            Memory::WriteFloat32(car + kActPos + 4, RdF(car + 1876) + 3000.0f);
        }
        Memory::WriteFloat32(car + kActSpeed, 0.0f);
        Memory::WriteFloat32(car + kActSpeed + 4, 0.0f);
    }
    // While the game stops everything but our player (it dies), the cars' own frame does not run: their models are
    // put where they are all the same (their riders went on without them).
    struct Models {
        ~Models() {
            if (Memory::Read8(kSceneStopNow) == 0) return;
            for (int i = 1; i < 4; ++i) {
                const uint32_t car = CarOf(i);
                if (car == 0 || Memory::Read8(car + 292) == 0) continue;
                GuestCall mdl;
                mdl.c->gpr[3] = car;
                mdl.Run(0x800A3710u);   // dEnJrClownBase_c::calcMdl
            }
        }
    } models;
    uint32_t seated = 0;
    struct Leave {   // those who are in one no longer
        uint32_t& now;
        ~Leave() {
            for (int i = 1; i < 4; ++i) {
                if ((g.carSeated & ~now & (1u << i)) == 0 || !InRam(g.puppets[i].actor)) continue;
                GuestCall off;
                off.c->gpr[3] = g.puppets[i].actor;
                off.c->gpr[4] = 79;
                off.Run(0x80056CB0u);
            }
            g.carSeated = now;
        }
    } leave{seated};
    if (!g.carOffKnown) { g.carOff[0] = 0.0f; g.carOff[1] = 4.0f; }   // (not in ours yet: as it will be)
    for (int i = 1; i < 4; ++i) {
        const int slot = ServerSlotOfPuppet(i);
        const Puppet& pp = g.puppets[i];
        if (slot < 0 || !InRam(pp.actor) || !pp.shown || pp.dead || view.peers[slot].samples == 0) continue;
        const PlayerState& s = view.peers[slot].recent[0].state;
        if (s.area != g.area || s.course != g.course || (s.layer & kLayerCar) == 0) continue;
        const uint32_t car = CarOf(i);
        if (car == 0) continue;
        const uint32_t who = s.character <= 3 ? s.character : Memory::Read32(pp.actor + kPyCharacter);   // (chosen after their stand-in was made: theirs all the same)
        if ((g.carsShown & (1u << i)) == 0 || g.carLetter[i] != who) {
            g.carsShown |= 1u << i;
            g.carLetter[i] = who;
            GuestCall emblem;   // their character's letter on it, as when a player gets in
            emblem.c->gpr[3] = car;
            emblem.c->gpr[4] = who;
            emblem.Run(0x808116B0u);
            OLOG("online: player %d's clown car has the letter of character %u (told %u)\n", slot + 1, who, pp.character);
            OLOG("online: player %d is in their clown car (%08X: %08X %08X, stops %02X %02X)\n", slot + 1, car, Memory::Read32(car + 8),
                 Memory::Read32(car + 12), Memory::Read8(car + 910), Memory::Read8(car + 912));
        }
        Memory::Write8(car + 292, 1);
        Memory::WriteFloat32(car + kActPos, RdF(pp.actor + kActPos) + g.carOff[0]);
        Memory::WriteFloat32(car + kActPos + 4, RdF(pp.actor + kActPos + 4) + g.carOff[1]);
        if (g.carOffKnown) Memory::WriteFloat32(car + kActPos + 8, g.carZ);
        if (InRam(bg)) g.emptyCar[i] = {slot, RdF(car + kActPos) - RdF(bg + 0x38), RdF(bg + 0x3C) - RdF(car + kActPos + 4)};
        // Its propeller turns as ours does (the car's own move, not run here, sees to that), with the blur under it.
        if (const uint32_t ours = OurCarSeat(); ours != 0) {
            g.carProp[0] = Memory::Read32(ours + 1852);
            g.carProp[1] = Memory::Read32(ours + 1856);
        }
        Memory::Write32(car + 1852, g.carProp[0]);
        Memory::Write32(car + 1856, g.carProp[1]);
        {
            GuestCall blur;
            blur.c->gpr[3] = car;
            blur.Run(0x800A37F0u);   // dEnJrClownBase_c::calcPropEffect
        }
        for (int k = 0; k < 3; k += 2) Memory::Write16(car + kActAngle + 2 * k, Memory::Read16(pp.actor + kActAngle + 2 * k));
        const int face = Memory::Read8(pp.actor + kActDirection) != 0 ? -0x800 : 0x800, now = static_cast<int16_t>(Memory::Read16(car + kActAngle + 2));
        Memory::Write16(car + kActAngle + 2, static_cast<uint16_t>(now + std::clamp(face - now, -0x100, 0x100)));
        {   // and they sit in it: status 79 (riding one) with the seat's place, as the car gives it to its own rider
            GuestCall seat;
            const uint32_t at = seat.Scratch(0);
            seat.c->gpr[3] = at;
            seat.c->gpr[4] = car;
            seat.Run(0x800A42B0u);   // dEnJrClownBase_c::getCockpitMtx
            // Turned the way the car faces, eased, as PClownCarMove turns its own rider.
            const float much = std::clamp(static_cast<int16_t>(Memory::Read16(car + kActAngle + 2)) * RdF(0x8093798Cu), -32000.0f, 32000.0f);
            const int body = static_cast<int16_t>(Memory::Read16(car + 3402));
            Memory::Write16(car + 3402, static_cast<uint16_t>(body + std::clamp((std::isfinite(much) ? static_cast<int>(much) : 0) - body, -0x300, 0x300)));
            const uint32_t turn = seat.Scratch(48);
            Memory::Write16(turn, Memory::Read16(car + 3402));
            seat.c->gpr[3] = at;
            seat.c->gpr[4] = turn;
            seat.Run(0x8016EDD0u);   // mMtx_c::YrotM
            GuestCall rides;
            rides.c->gpr[3] = pp.actor;
            rides.c->gpr[4] = 79;
            rides.Run(0x80056C70u);
            seat.c->gpr[3] = pp.actor;
            seat.c->gpr[4] = at;
            seat.Run(0x8013B610u);   // dAcPy_c::setRideJrCrownMtx
            g.carSeated |= 1u << i;
            seated |= 1u << i;
        }
        Memory::Write8(car + 840, Memory::Read8(pp.actor + kActDirection));
        if (g.traceProfile == 4 && g.courseFrames % 180 == 0) {   // testing: theirs beside ours
            for (const uint32_t c : {CarOf(0), car}) {
                OLOG("online: car %08X: visible %u hidden %u flags %08X layer %u z %.0f scale %.2f state %s rider %08X model at %.0f,%.0f,%.0f | %08X %08X %08X %08X %02X %02X\n", c,
                     Memory::Read8(c + 292), Memory::Read8(c + 876), Memory::Read32(c + 288), Memory::Read8(c + 908), RdF(c + kActPos + 8), RdF(c + 220),
                     StateName(EnemyState(c)).c_str(), Memory::Read32(c + kCarRider), RdF(c + 124 + 12), RdF(c + 124 + 28), RdF(c + 124 + 44),
                     Memory::Read32(c + 1348), Memory::Read32(c + 1864), Memory::Read32(c + 1868), Memory::Read32(c + 1940), Memory::Read8(c + 3724), Memory::Read8(c + 3732));
                OLOG("online: car %08X: base %08X %08X layer %02X stops %02X %02X, the game's %08X, own list %08X %08X\n", c, Memory::Read32(c + 8),
                     Memory::Read32(c + 12), Memory::Read8(c + 908), Memory::Read8(c + 910), Memory::Read8(c + 912), Memory::Read32(g.sda - 22920),
                     Memory::Read32(c + 864), Memory::Read32(c + 868));
            }
        }
        for (int k = 0; k < 2; ++k) Memory::WriteFloat32(car + kActSpeed + 4 * k, g.carBumps ? RdF(pp.actor + kActSpeed + 4 * k) : 0.0f);
    }
}

// Captain Bowser's ship flies by the screen's place and two counters of his own, one frame a frame (+5916 across,
// 360 round; +5920 up and down, 260 round), each from when his fight began there. Online they go by the stage's
// frame count, which all in an area share, so that he is at the same place on every screen: eased onto it.
constexpr uint32_t kBowserPhase = 5870, kBowserSwayX = 5916, kBowserSwayY = 5920;   // (phase 0: the fight)
bool BowserFlies(uint32_t actor) {
    return Memory::Read32(actor + 0x60) == kCaptainBowserVt && Memory::Read8(actor + kBowserPhase) == 0;
}
void SwayBowser() {
    if (!OthersInCourse()) return;
    const uint32_t now = Memory::Read32(kStageFrames);
    for (const auto& [flag, actor] : g.flagToActor) {
        if (!InRam(actor) || Memory::Read32(actor + kActSpawnFlag) != flag || !BowserFlies(actor)) continue;
        for (const auto& [at, round] : {std::pair<uint32_t, float>{kBowserSwayX, 360.0f}, {kBowserSwayY, 260.0f}}) {
            const float mine = RdF(actor + at);
            if (!std::isfinite(mine) || mine < 2.0f || mine > round - 4.0f) continue;   // (it is about to go round: by itself)
            float off = static_cast<float>(now % static_cast<uint32_t>(round)) - mine;
            if (off > round * 0.5f) off -= round;
            if (off < -round * 0.5f) off += round;
            if (std::fabs(off) < 1.5f) continue;
            // (whole numbers: he compares them with the end exactly)
            Memory::WriteFloat32(actor + at, std::round(std::clamp(mine + std::clamp(off, -2.0f, 2.0f), 1.0f, round - 2.0f)));
        }
    }
}

void JoinFollow(const OnlineClient::View& view) {
    if (!g.join.following) {
        if (g.join.after != 0) --g.join.after;
        return;
    }
    if (!InRam(g.localPlayer)) return;
    if (g.localDead || g.cleared || ++g.join.frames > 600) {
        g.join.following = false;
        return;
    }
    const auto good = [&](int slot) {
        if (slot < 0) return false;
        const OnlineClient::PeerView& p = view.peers[slot];
        if (!p.connected || p.samples == 0 || OnlineClient::NowMs() - p.recent[0].arrivedMs > 3000.0) return false;
        const PlayerState& s = p.recent[0].state;
        return s.course == g.course && s.area == g.area && (s.flags & kPsVisible) != 0 &&
               (s.flags & (kPsDead | kPsGoal)) == 0;
    };
    if (!good(g.join.slot)) {
        g.join.slot = JoinPick(view, g.course, g.area);
        if (g.join.slot >= 0) OLOG("online: auto-scroll: on to player %d\n", g.join.slot + 1);
    }
    if (g.join.car) {
        JoinByCar(view);
        return;
    }
    bool ground = true;
    if (g.join.slot >= 0) {
        const OnlineClient::PeerView& p = view.peers[g.join.slot];
        const PlayerState& s = p.recent[0].state;
        if (s.autoSeq != g.join.seq) {   // (between their states the scroll runs on here by itself)
            g.join.seq = s.autoSeq;
            WriteAutoScroll(s);
            g.autoRan = std::max(g.autoRan, s.autoRan);
        }
        Pose pose;
        if (PeerPose(p, OnlineClient::NowMs(), pose) && pose.s.area == g.area) {   // (where their stand-in is shown)
            g.join.x = pose.s.pos[0];
            g.join.y = pose.s.pos[1];
        }
        ground = (s.autoFlags & kAutoOnGround) != 0;
    }
    const bool entering = (Memory::Read32(kPlayersInDemo) & 1u) != 0 || g.courseFrames < 10;
    if (entering) {   // our entrance's stop would hold the scroll here while theirs goes on
        const uint8_t st = Memory::Read8(kSceneStopNext);
        if ((st & 9u) != 0) {
            Memory::Write8(kSceneStopNext, static_cast<uint8_t>(st & ~9u));
            Memory::Write8(kSceneStopNow, static_cast<uint8_t>(Memory::Read8(kSceneStopNow) & ~9u));
        }
    } else {
        ++g.join.ready;
    }
    Memory::WriteFloat32(g.localPlayer + kActPos, g.join.x);
    Memory::WriteFloat32(g.localPlayer + kActPos + 4, g.join.y);
    Memory::WriteFloat32(g.localPlayer + kActSpeed, 0.0f);
    Memory::WriteFloat32(g.localPlayer + kActSpeed + 4, 0.0f);
    if (!entering && (ground || g.join.ready > 45)) {
        g.join.following = false;
        g.join.after = 60;
        // Blinking, and not to be hurt for five seconds, as after a hit (daPlBase_c's timer, which it counts down
        // itself): put down among enemies, there was no time to get away. (Pits still count.)
        if (Memory::Read32(g.localPlayer + kPyNoDamage) < 300) Memory::Write32(g.localPlayer + kPyNoDamage, 300);
        OLOG("online: auto-scroll: in at %.0f,%.0f with player %d after %u frames (%s)\n", g.join.x, g.join.y, g.join.slot + 1,
             g.join.frames, ground ? "on the ground" : "in the air");
    }
}

// ---- the stage's frame count, one for all in an area ----
// What goes back and forth by the clock (spiked pillars, many lifts: dPosGoAndComeExeFrm_c) takes its place
// from the stage's frame count as it is made, then runs by itself. Each game counts from when it came in:
// for one coming in later they were somewhere else in their round. So a stage is made with the count of the
// others there; and the count behind goes on to the one ahead, those placed by it placed again.
uint32_t RoomStageFrames(const OnlineClient::View& view, uint16_t course, uint8_t area, int* slot) {
    uint32_t best = 0;
    for (int i = 0; i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& p = view.peers[i];
        if (i == view.localSlot || !p.connected || p.samples == 0) continue;
        const double since = OnlineClient::NowMs() - p.recent[0].arrivedMs;
        const PlayerState& s = p.recent[0].state;
        if (since > 1000.0 || s.course != course || s.area != area || s.stageFrames == 0) continue;
        const uint32_t there = s.stageFrames + static_cast<uint32_t>(std::max(0.0, since) / kFrameMs);
        if (there > best) { best = there; *slot = i; }
    }
    return best;
}

void FollowStageFrames(const OnlineClient::View& view) {
    int slot = -1;
    const uint32_t theirs = RoomStageFrames(view, g.course, g.area, &slot);
    const uint32_t ours = Memory::Read32(kStageFrames);
    if (theirs <= ours + 3) return;
    Memory::Write32(kStageFrames, theirs);
    if (theirs > ours + 30 && g.clockLogs++ < 60) {
        OLOG("online: stage frame count %u -> %u, as in player %d's game\n", ours, theirs, slot + 1);
    }
}

// dScStage_c, as it is made: its counts put to 0, before anything of the course is.
extern "C" void func_80925B40(CpuContext* ctx);
extern "C" void Online_StageResetCounts(CpuContext* ctx) {
    const uint32_t stage = ctx->gpr[3];
    func_80925B40(ctx);
    if (!g.active || g.coop || g.offline || !g.viaCourseIn || !InRam(stage)) return;
    if (Memory::Read32(kStageGameMode) == kGameModeTitleReplay) return;
    const uint16_t course = static_cast<uint16_t>((Memory::Read8(stage + 0x120C) << 8) | Memory::Read8(stage + 0x120D));
    if (NotACourse(course) || SoloCourse(course) != 0) return;
    OnlineClient::View view;
    OnlineClient::GetView(view);
    int slot = -1;
    const uint32_t theirs = RoomStageFrames(view, course, Memory::Read8(stage + 0x120E), &slot);
    if (theirs == 0) return;
    Memory::Write32(kStageFrames, theirs);
    if (g.clockLogs++ < 60) OLOG("online: the stage is made at frame count %u, as in player %d's game\n", theirs, slot + 1);
}
REGISTER_NATIVE_FUNCTION_AS(0x80925B40, Online_StageResetCounts, "Online_StageResetCounts_80925b40");

// dPosGoAndComeExeFrm_c: made (no longer an older one at that address), placed by the count, started from
// an end by hand (an event: not by the count), run a frame.
extern "C" void func_800D77D0(CpuContext* ctx);
extern "C" void Online_ClockMoverInit(CpuContext* ctx) {
    g.clockMovers.erase(ctx->gpr[3]);
    func_800D77D0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x800D77D0, Online_ClockMoverInit, "Online_ClockMoverInit_800d77d0");
extern "C" void func_800D7880(CpuContext* ctx);
// Coming out of its wait at an end it turns round. Placed anew while it waited, that turned the way it had just been given:
// it stood at the other end, or went a whole round the wrong way. So it is brought out of its wait first.
void PlaceMover(CpuContext* ctx) {
    const uint32_t mover = ctx->gpr[3];
    if (g.active && !g.coop && !g.offline && InMem(mover) && InMem(Memory::Read32(mover))) {
        GuestCall state;
        state.c->gpr[3] = mover;
        if (state.Run(Memory::Read32(Memory::Read32(mover) + 40)) == 0x803717E0u) {   // dPosGoAndComeExeFrm_c::StateID_Wait
            const bool byClock = g.clockMovers.count(mover) != 0;
            GuestCall out;
            out.c->gpr[3] = mover;
            out.Run(0x800D79B0u);   // changeStateToAccel
            if (byClock) g.clockMovers.insert(mover);
        }
    }
    func_800D7880(ctx);
}
extern "C" void Online_ClockMoverPlace(CpuContext* ctx) {
    g.clockMovers.insert(ctx->gpr[3]);
    PlaceMover(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x800D7880, Online_ClockMoverPlace, "Online_ClockMoverPlace_800d7880");
extern "C" void func_800D7980(CpuContext* ctx);
extern "C" void Online_ClockMoverStartFar(CpuContext* ctx) {
    g.clockMovers.erase(ctx->gpr[3]);
    func_800D7980(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x800D7980, Online_ClockMoverStartFar, "Online_ClockMoverStartFar_800d7980");
extern "C" void func_800D79B0(CpuContext* ctx);
extern "C" void Online_ClockMoverStartNear(CpuContext* ctx) {
    g.clockMovers.erase(ctx->gpr[3]);
    func_800D79B0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x800D79B0, Online_ClockMoverStartNear, "Online_ClockMoverStartNear_800d79b0");
extern "C" void func_800D7820(CpuContext* ctx);
extern "C" void Online_ClockMoverExecute(CpuContext* ctx) {
    const uint32_t mover = ctx->gpr[3];
    if (g.active && g.inCourse && !g.coop && !g.offline && g.clockMovers.count(mover) != 0) {
        const uint32_t now = Memory::Read32(kStageFrames), last = Memory::Read32(mover + 112);
        if (now != last && now != last + 1) {   // the count went on without it (put to another game's)
            PlaceMover(ctx);
            ctx->gpr[3] = mover;
            if (g.clockLogs++ < 60) {
                OLOG("online: mover %08X (profile %u) placed again: frame count %u -> %u\n", mover, Profile(ctx->gpr[31]), last, now);
            }
        }
    }
    func_800D7820(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x800D7820, Online_ClockMoverExecute, "Online_ClockMoverExecute_800d7820");

// Started from the midway flag (dInfo_c +2804: which; -1 none), the game puts the players at the place kept with it,
// whatever entrance the stage has: in the area we join another player in, that was somewhere out of the screen, and our
// player died there at once. (Worked out anew by the game at every start of a course.)
constexpr uint32_t kInfoFromMidway = 2804;
void NotFromMidway() {
    const uint32_t info = Memory::Read32(kInfoInstance);
    if (!InRam(info) || static_cast<int32_t>(Memory::Read32(info + kInfoFromMidway)) < 0) return;
    OLOG("online: not from the midway flag (its place: %.0f,%.0f): beside another player\n", RdF(info + 16), RdF(info + 20));
    Memory::Write32(info + kInfoFromMidway, 0xFFFFFFFFu);
}

extern "C" void Online_CreateCourseInit(CpuContext* ctx) {
    if (g.active && !g.coop && (g.join.car || g.join.making)) NotFromMidway();
    // Into another area of the online course (a pipe, a door): the game marks every player that had an
    // actor as playing, our puppets too, and would make real players 2-4 for them (their HUD counters,
    // invisible players the camera waits for). Only this game's player plays; the puppets are made again.
    if (g.active && g.inCourse && Memory::Read16(kNowScene) == kSceneStage) {
        for (int i = 1; i < kPuppetSlots; ++i) {
            if (g.puppets[i].actor != 0) Memory::Write32(kPlayerEntry + 4 * i, 0);
        }
    }
    if (g.active && g.coop && g.viaCourseIn) {   // testing: the game's own player 2 (Luigi), remote 2
        Memory::Write32(kPlayerEntry + 4, 1);
        Memory::Write32(kPlayerType + 4, 1);
        Memory::Write32(kPlayerEntry + 8, 0);
        Memory::Write32(kPlayerEntry + 12, 0);
    }
    func_8005EF50(ctx);
    if (!g.active) return;
    if (GameMenus::HasProfile(kProfileOpeningTitle)) return;   // the title screen's demo course
    // The title's demo replays (dScStage_c::m_gameMode 3: a recorded course, played by the game itself,
    // one player or more): never online. Each idle game plays its own; joined, they would push their
    // enemies, kills and items into each other's recording (a memory stomp and a crash, both games).
    if (Memory::Read32(kStageGameMode) == kGameModeTitleReplay) {
        OLOG("online: the title's demo replay: not online\n");
        return;
    }
    if (!g.viaCourseIn) return;   // a cutscene (Newer's opening, ...): the game's own players only
    OLOG("online: course init: entries %u %u %u %u, in course %d (t=%lld)\n", Memory::Read32(kPlayerEntry),
         Memory::Read32(kPlayerEntry + 4), Memory::Read32(kPlayerEntry + 8), Memory::Read32(kPlayerEntry + 12),
         g.inCourse ? 1 : 0, static_cast<long long>(WallMs()));
    for (int i = 1; i < kPuppetSlots; ++i) {
        if (Memory::Read32(kPlayerEntry + 4 * i) != 0 && !g.coop) return;   // more than one player in this game
    }
    const uint32_t stage = Memory::Read32(kStageInstance);
    if (!InRam(stage)) return;
    g.area = Memory::Read8(stage + 0x120E);
    const uint16_t course = static_cast<uint16_t>((Memory::Read8(stage + 0x120C) << 8) | Memory::Read8(stage + 0x120D));
    // Playable courses only (STAGE_e): 1-9, ghost house, towers, castles, the map enemies' courses,
    // the cannon and the airship. Not Toad houses, cutscenes (Newer's opening is 40), the title, credits.
    const uint8_t number = static_cast<uint8_t>(course & 0xFF);
    if (!(number <= 8 || (number >= 20 && number <= 24) || (number >= 32 && number <= 37)) && LevelOf(course) == nullptr) return;
    if (NotACourse(course)) return;   // the title screen's, the opening's, the ending's
    if (const int shown = SoloCourse(course); shown != 0) {
        // A switch palace: one player at a time, each in their own game (no stand-ins, nothing shared).
        if (g.soloLogged != course) {
            g.soloLogged = course;
            OLOG("online: course %s (slot %d-%d, kind %d) is played alone: no other players in it here\n",
                 CourseLabel(course).c_str(), (course >> 8) + 1, (course & 0xFF) + 1, shown);
        }
        g.pendingStart = kNoCourse;
        return;
    }
    if (g.offline) {   // testing: the game as it is, alone
        OLOG("online: offline test: in course %d-%d\n", (course >> 8) + 1, (course & 0xFF) + 1);
        g.pendingStart = kNoCourse;
        return;
    }
    EnterCourse(course, !g.inCourse);
    if (!g.inCourse) { ++g.entries; g.entryFrames = 0; }   // in from outside the course (not another area of it)
    g.inCourse = true;
    g.tearingDown = false;
    g.courseFrames = 0;
    g.autoRan = 0;
    JoinMade();
    g.respawned.clear();
    g.goneOff.clear();
    g.wentAt.clear();
    g.wanted.clear();
    for (int i = 0; i < kMaxPlayers; ++i) { g.peerScreen[i].on = false; g.peerTiles[i].on = false; }
    RespawnBosses();
    g.bossFrame = 0x80000000u;
    g.bossSince.clear();
    g.bossSettled.clear();
    g.hits.clear();
    g.bridgeTold = {};
    g.shotHits.clear();
    g.shownShots.clear();
    g.throwsToTell.clear();
    g.firesToTell.clear();
    g.meteorKey = 0;
    g.bursts.clear();
    g.meteorsBurst.clear();
    g.meteorsOpened.clear();
    g.throwsToSet.clear();
    g.thrown.clear();
    g.throwsBroken.clear();
    g.solidAt.clear();
    g.safeTill.clear();
    g.beatenBy.clear();
    g.itemGiven.clear();
    g.itemAsked.clear();
    g.itemTouched.clear();
    g.donuts.clear();
    g.donutDepth = 0;
    g.screws.clear();
    g.itemAwayWas.clear();
    g.aheadStuck = false;
    g.introPhase = g.introTold = 0;
    g.fightOnFor = 0;
    g.fightShield = 0;
    g.carOffKnown = false;
    g.carsShown = 0;
    g.carSeated = 0;
    for (auto& e : g.emptyCar) e = {};
    for (auto& at : g.carBumpAt) at = 0;
    g.introFrames = g.aheadFrames = g.heldMusic = 0;
    g.flagToKey.clear();
    g.sameSpot.clear();
    g.sameSpotOf = 0;
    g.flagToActor.clear();
    g.keyToFlag.clear();
    g.netItems.clear();
    g.actorToNet.clear();
    g.yoshis.clear();
    g.yoshiKeys.clear();
    g.touchActors.clear();
    g.yoshiRemote.clear();
    g.yoshiRemoteSeq.clear();
    g.yoshiAnimSeq.clear();
    g.yoshiRunAt.clear();
    g.platformBorn.clear();
    g.platformAhead.clear();
    g.platformOlder.clear();
    g.platTrack.clear();
    g.platSent.clear();
    for (auto& on : g.standOn) on = {};
    g.entSent.clear();
    g.coinHome.clear();
    g.goneTold.clear();
    g.goneHeard = 0;
    for (auto& screen : g.slotScreen) screen = {};
    for (auto& step : g.stepped) step = {};
    g.momentary = 0;
    g.ourStep = 0;
    g.ourStepOff = 0;
    g.lastReportSeq.clear();
    g.redStarted = false;
    g.redTaken.clear();
    g.redRingOwed = false;
    g.redRingHeard = g.redResent = 0;
    g.redRing = g.redRingFlag = 0;
    g.redRingGone = false;
    g.redEvent = -1;
    g.redGoneAt = g.redOffHeld = 0;
    g.redTakenSeq = 0;
    g.lastAppliedState.clear();
    g.remoteDrivenAt.clear();
    g.ownBounces.clear();
    g.playedBounces.clear();
    g.heldTiles.clear();
    g.sit = {};
    g.entityOwner.clear();
    g.runnerQuiet.clear();
    g.cannons.clear();
    g.ownShots.clear();
    g.rocksWaiting.clear();
    g.rockKeys.clear();
    g.madeShots.clear();
    g_ownDropEvents.clear();
    g_madeAgainAt.clear();
    for (auto& at : g_dropResendAt) at[0] = at[1] = 0;
    for (bool& here : g_dropPeerHere) here = false;
    g.ownRocks.clear();
    g.belts.clear();
    g.stretchParents.clear();
    g.beltRounds.clear();
    g.entityGen.clear();
    g.genChangedAt.clear();
    g.nearerSince.clear();
    g.localTouch.clear();
    g.touchFrom.clear();
    g.lastRemoteState.clear();
    g.stateMismatch.clear();
    g_riddenRunner.clear();
    g.lastSentFrame.clear();
    g.gliding = false;
    g.glideHold = 0;
    g.lastStepFrame = 0;
    g.localDead = false;
    g.pswBits = 0;
    for (uint32_t& t : g.pswTime) t = 0;
    OLOG("online: course %d-%d area %u (time %u in)\n", (course >> 8) + 1, (course & 0xFF) + 1, g.area + 1, g.entries);
    if (g.traceProfile == 3) {   // testing: this area's ways out (a pipe or door to go into)
        const uint32_t cd = Memory::Read32(kCdInstance), file = cd + 944u * g.area;
        const uint32_t list = InMem(cd) ? Memory::Read32(file + 32) : 0, count = InMem(cd) ? Memory::Read32(file + 144) : 0;
        for (uint32_t i = 0; InMem(list) && i < count && i < 40; ++i) {
            const uint32_t e = list + 20 * i;
            if (Memory::Read8(e + 9) == 0) continue;
            OLOG("online: test: way out %u at %u,-%u type %u to area %u entrance %u\n", Memory::Read8(e + 8), Memory::Read16(e), Memory::Read16(e + 2),
                 Memory::Read8(e + 11), Memory::Read8(e + 9), Memory::Read8(e + 10));
        }
    }
    ODBG("online: entries before puppets %u %u %u %u\n", Memory::Read32(kPlayerEntry), Memory::Read32(kPlayerEntry + 4),
         Memory::Read32(kPlayerEntry + 8), Memory::Read32(kPlayerEntry + 12));
    CreatePuppets();
    OLOG("online: entries after puppets %u %u %u %u\n", Memory::Read32(kPlayerEntry), Memory::Read32(kPlayerEntry + 4),
         Memory::Read32(kPlayerEntry + 8), Memory::Read32(kPlayerEntry + 12));
}
REGISTER_NATIVE_FUNCTION_AS(0x8005EF50, Online_CreateCourseInit, "Online_CreateCourseInit_8005ef50");

// The midway point taken by this player: everyone in the course gets it.
extern "C" void Online_SetCyuukanData(CpuContext* ctx) {
    if (g.active && g.inCourse && !g.applyingRemote && ctx->gpr[6] == 0 && !g.haveMidway) {
        g.haveMidway = true;
        Event e;
        e.type = kEvMidway;
        e.course = g.course;
        // (and the area it is in: dCyuukan_c keeps the area it was set in, with the entrance)
        const uint32_t stage = Memory::Read32(kStageInstance);
        const uint32_t area = InRam(stage) ? Memory::Read8(stage + 0x120E) : 0;
        e.a = (ctx->gpr[4] & 0xFF) | ((ctx->gpr[5] & 0xFF) << 8) | ((ctx->gpr[7] & 0xFF) << 16) | (area << 24);
        OnlineClient::SendEvent(e);
    }
    func_8008EF30(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x8008EF30, Online_SetCyuukanData, "Online_SetCyuukanData_8008ef30");

// This player reached the goal pole: the others hear of it.
// dAcPy_c::isSpinLiftUpEnable: a stand-in waits in a demo state (it runs none of its own moves), which
// would stop a spin next to it lifting it; it can be lifted when its player is in the course here.
extern "C" void func_8012F1A0(CpuContext* ctx);
extern "C" void Online_SpinLiftUpEnable(CpuContext* ctx) {
    const int puppet = g.active && g.inCourse ? PuppetIndex(ctx->gpr[3]) : -1;
    if (puppet > 0) {
        // Not one lifting or holding someone in their game (both lifting each other at once), nor the one
        // holding us.
        const Puppet& pp = g.puppets[puppet];
        // Nor one another player holds up. Nor one just being put where another player is (it would be in our hands at once), nor we then.
        const bool ok = pp.shown && !pp.lifting && !pp.riding && g.carriedBy != puppet && pp.headOf < 0 && !pp.placing && !g.join.Placing();
        if (!ok && pp.shown && g.liftRefuseLogs < 40 && g.seq - g.liftRefuseAt > 60) {
            g.liftRefuseAt = g.seq;
            ++g.liftRefuseLogs;
            OLOG("online: puppet %d not liftable (lifting %d, riding %d, holds us %d, on player %d's head, placing %d, we %d)\n", puppet,
                 pp.lifting ? 1 : 0, pp.riding ? 1 : 0, g.carriedBy == puppet ? 1 : 0, pp.headOf, pp.placing ? 1 : 0,
                 g.join.Placing() ? 1 : 0);
        }
        ctx->gpr[3] = ok ? 1 : 0;
        return;
    }
    func_8012F1A0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x8012F1A0, Online_SpinLiftUpEnable, "Online_SpinLiftUpEnable_8012f1a0");

// dPyMdlBase_c::releaseBodyAnm puts the main animation (+340) back on the upper body; on a Yoshi there
// is none (-1: the rider's animation plays) and it would look up animation -1 (a bad resource, then
// a jump to 0). Only the upper body's own animation goes then.
extern "C" void func_800D62F0(CpuContext* ctx);
extern "C" void Online_ReleaseBodyAnm(CpuContext* ctx) {
    const uint32_t mdl = ctx->gpr[3];
    if (InRam(mdl) && Memory::Read32(mdl + kMdlAnm) == 0xFFFFFFFFu) {
        if (g.bodyAnmLogs < 5) {
            ++g.bodyAnmLogs;
            OLOG("online: body animation let go on a model with no main animation (%08X): skipped\n", mdl);
        }
        Memory::Write32(mdl + kMdlBodyAnm, 0xFFFFFFFFu);
        return;
    }
    func_800D62F0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x800D62F0, Online_ReleaseBodyAnm, "Online_ReleaseBodyAnm_800d62f0");

// Who enemies see. The game looks for players among those it counts as in the game (kPlayersAlive): here
// only our own. A boo, a Broozer, anything that goes for the nearest player or asks whether one is in reach or
// looking at it, went for this game's player whoever was nearer, and each game's copy for another one. During an
// enemy's turn (and only then: that count also decides deaths, goals and the camera) the stand-ins count too, those on
// whose player's screen it is.
// Not for blocks, items and doors. Bosses only as they look for the nearest player: their intros wait for
// everyone counted to stand ready.
uint8_t TargetablePuppets() {
    uint8_t mask = 0;
    for (int i = 1; i < kMaxPlayers && i < 4; ++i) {
        const Puppet& p = g.puppets[i];
        if (p.shown && !p.dead && InRam(p.actor)) mask |= static_cast<uint8_t>(1u << i);
    }
    return mask;
}
// Of those, the ones on whose screen an actor is: as on one shared screen, an enemy only goes for a player who
// can see it (not for one anywhere in the course).
uint8_t PuppetsSeeing(uint32_t actor) {
    uint8_t mask = TargetablePuppets();
    if (mask == 0 || !InRam(actor)) return 0;
    const float x = RdF(actor + kActPos) + RdF(actor + kActCenter), y = RdF(actor + kActPos + 4) + RdF(actor + kActCenter + 4);
    constexpr float kMore = 24.0f;
    for (int i = 1; i < kMaxPlayers && i < 4; ++i) {
        if ((mask & (1u << i)) == 0) continue;
        const Game::PeerScreen& s = g.peerScreen[i];
        const bool on = s.on ? x > s.left - kMore && x < s.left + s.width + kMore && y < s.top + kMore && y > s.top - s.height - kMore
                             : std::fabs(RdF(g.puppets[i].actor + kActPos) - x) < 250.0f &&
                               std::fabs(RdF(g.puppets[i].actor + kActPos + 4) - y) < 150.0f;
        if (!on) mask &= static_cast<uint8_t>(~(1u << i));
    }
    return mask;
}
struct SeePuppets {
    uint8_t added = 0;
    explicit SeePuppets(uint8_t who) {
        if (who == 0) return;
        const uint8_t alive = Memory::Read8(kPlayersAlive);
        added = static_cast<uint8_t>(who & ~alive);
        if (added != 0) Memory::Write8(kPlayersAlive, alive | added);
    }
    ~SeePuppets() {
        if (added != 0) Memory::Write8(kPlayersAlive, static_cast<uint8_t>(Memory::Read8(kPlayersAlive) & ~added));
    }
};
constexpr uint32_t kBaseGroup = 0x0E;   // u8 fBase_c: its group (2: actors)

// A switch set off by a player being somewhere (AC_IFSWICH: in a location, on its ground...; the skull blocks of
// Bowser's Keep and the statues they fire): it looked for our own player only. Stood on by one player, that game switched
// it on and told the others, whose own found nobody there and switched it off again, and so on back and forth: the statues
// fired in one game and not in another. Now it sees every player, as on one console, in each game; and one that is only
// on while someone is there is left to that (SyncFlags).
constexpr uint16_t kProfileIfSwitch = 69;
constexpr uint32_t kPyFootBits = 492 + 136, kFootAny = 0x1FE000, kFootSet = 0x2000;   // dBc_c's: what is under the feet
extern "C" void func_80162120(CpuContext* ctx);
void RunIfSwitch(CpuContext* ctx, uint32_t a) {
    const uint32_t event = Memory::Read8(a + 1004);
    const bool whileThere = ((Memory::Read32(a + 992) >> 4) & 15) == 2;
    if (whileThere && event < 64) g.momentary |= 1ull << event;
    const uint32_t mng = Memory::Read32(kSwitchInstance);
    const uint64_t before = InRam(mng) ? ReadFlags(mng) : 0;
    const uint8_t who = TargetablePuppets();
    uint32_t feet[4] = {};
    for (int i = 1; i < 4; ++i) {
        if ((who & (1u << i)) == 0) continue;
        const uint32_t at = g.puppets[i].actor + kPyFootBits;
        feet[i] = Memory::Read32(at);
        const bool ground = g.puppets[i].ground;
        Memory::Write32(at, (feet[i] & ~kFootAny) | (ground ? kFootSet : 0));
    }
    {
        SeePuppets see(who);
        func_80162120(ctx);
    }
    for (int i = 1; i < 4; ++i) if ((who & (1u << i)) != 0) Memory::Write32(g.puppets[i].actor + kPyFootBits, feet[i]);
    const uint64_t after = InRam(mng) ? ReadFlags(mng) : 0;
    if (after != before && g.ifSwitchLogs++ < 80) {
        OLOG("online: switch %u at frame %u: %s (players %02X seen)\n", event + 1, g.courseFrames, ((after >> (event & 63)) & 1) != 0 ? "on" : "off", who | 1u);
    }
}
// A switch that picks one of its events at random (AC_RANDSWICH, dice of 8-9 and others: which way it goes; not AC_RNSWICH, 70: that one puts its events on in turn,
// every game the same): each game picked its own and told the others, so all of them were on in every game. Now the lowest
// player's game in the area picks, and the others get its events (SyncFlags): to theirs, nothing has changed since it last
// picked (+984: what it last saw of the events that set it off).
constexpr uint16_t kProfileRandomSwitch = 67;
void HoldRandomSwitch(uint32_t a) {
    int picker = g.localSlot;
    for (int i = 0; i < g.localSlot && i < kMaxPlayers; ++i) {
        if (g.slotScreen[i].here) { picker = i; break; }
    }
    if (picker == g.localSlot) return;
    const uint32_t mng = Memory::Read32(kSwitchInstance);
    if (!InRam(mng)) return;
    const uint32_t high = Memory::Read32(a + 976) & Memory::Read32(mng), low = Memory::Read32(a + 980) & Memory::Read32(mng + 4);
    if (high == Memory::Read32(a + 984) && low == Memory::Read32(a + 988)) return;
    Memory::Write32(a + 984, high);
    Memory::Write32(a + 988, low);
    if (g.ifSwitchLogs++ < 80) OLOG("online: random switch %08X: player %d's game picks\n", a, picker + 1);
}
// Cannons in pipes and on ships (daDokanCannon_c, daShipCannon_c) fire by a countdown that began as each game made them: the
// bullets of one game were up to a second and a half from the other's. Now by the course's clock, the same in every game,
// each cannon as far into its round as it was made (so those beside each other still take turns).
constexpr uint16_t kProfilePipeCannon = 545, kProfileShipCannon = 546, kProfileBanzai = 471;   // (471: the Banzai Bill launcher)
void CannonByClock(uint32_t a) {
    const uint16_t p = Profile(a);
    if (p != kProfilePipeCannon && p != kProfileShipCannon && p != kProfileBanzai) return;
    const uint32_t count = a + (p == kProfilePipeCannon ? 1584u : p == kProfileBanzai ? 3612u : 1596u);
    uint32_t round = 180;
    if (p == kProfileBanzai) round = Memory::Read32(a + 3596);
    if (p == kProfileShipCannon) {
        if (StateName(EnemyState(a)).find("::StateID_Wait") == std::string::npos) return;   // (one that turns: by its turns)
        if (Memory::Read32(a + 1600) != 0) round = Memory::Read32(a + 1608);
    }
    if (round < 10 || round > 6000) return;
    const uint32_t frames = Memory::Read32(kStageFrames);
    auto [it, isNew] = g.cannons.try_emplace(Memory::Read32(a), Game::Cannon{Memory::Read32(count) % round, frames});
    if (!isNew && it->second.frames == frames) return;   // (the clock stands)
    it->second.frames = frames;
    Memory::Write32(count, (it->second.first + round - frames % round) % round + 1);
}
// Spikes on a belt (daBeltNeedle_c) go round it from where they are placed, from when each game made them: by the course's
// clock now, each as many steps round as frames have gone by.
constexpr uint16_t kProfileBeltNeedle = 319;
constexpr uint32_t kBeltPlaces = 1036;   // how many places round its belt
void BeltByClock(uint32_t a) {
    const uint32_t frames = Memory::Read32(kStageFrames), places = Memory::Read32(a + kBeltPlaces);
    if (places == 0 || places > 4000 || !InMem(Memory::Read32(a + kActStateMgr))) return;
    const auto step = [a]() {
        GuestCall call;
        call.c->gpr[3] = a + kActStateMgr;
        call.Run(Memory::Read32(Memory::Read32(a + kActStateMgr) + 16));
    };
    auto [it, isNew] = g.belts.try_emplace(Memory::Read32(a), frames);
    uint32_t& round = g.beltRounds[places];
    if (round == 0) {   // how long a round is: till it is back where it was
        step();
        const float x = RdF(a + kActPos), y = RdF(a + kActPos + 4);
        for (uint32_t n = 1; n <= 8000; ++n) {
            step();
            if (n > 30 && std::fabs(RdF(a + kActPos) - x) + std::fabs(RdF(a + kActPos + 4) - y) < 0.3f) { round = n; break; }
        }
        if (round == 0) round = 1;   // (none found: left as they are)
        if (g.clockLogs++ < 60) OLOG("online: spikes round a belt of %u places: %u frames a round\n", places, round);
        if (round > 1) for (uint32_t n = 0; n < round - 1; ++n) step();   // (and the one it was put on by)
    }
    if (round < 2) { it->second = frames; return; }
    const uint32_t last = isNew ? 0 : it->second;
    const uint32_t behind = isNew ? frames % round : (frames == last ? 0 : (frames % round + round - (last + 1) % round) % round);
    it->second = frames;
    for (uint32_t n = 0; n < behind; ++n) step();
}
// Stretching mushrooms (daElasticKinoko_c) rise and sink by a count that began as each game made them, and a game in
// the course a moment before the others stayed that far ahead: the same mushroom was high in one game and low in
// another. Their round is fixed (a dot a frame as far as they go, then 120 frames' rest, up and down by turns), so where
// they are now follows from the stage's clock, the same in every game. Put, before each is run, where it is one frame
// before that; one already there is left alone.
// The parent (daElasticKinokoParent_c): how far they go (+976), how far they are (+980), its count (+986), up or down
// (+989). Those on its beat take their place from it, and only need the right one of their four states.
constexpr uint32_t kStretchRest = 120;
constexpr uint32_t kStretchParentMove = 0x80998138u, kStretchParentWait = 0x80998178u;
constexpr uint32_t kStretchByParent[4] = {0x80998038u, 0x80998078u, 0x809980B8u, 0x809980F8u};   // up, rest, down, rest
constexpr uint32_t kStretchAlone[4] = {0x80997EF8u, 0x80997F38u, 0x80997F78u, 0x80997FB8u};      // the same, by itself
void StretchByClock(uint32_t a) {
    const uint32_t clock = Memory::Read32(kStageFrames), state = EnemyState(a);
    const auto way = [](float reach) { return static_cast<uint32_t>(std::max(1.0f, std::ceil(reach))); };
    if (Profile(a) == kProfileStretchParent) {
        const float reach = RdF(a + 976);
        if ((state != kStretchParentMove && state != kStretchParentWait) || !(reach >= 0.0f && reach < 4000.0f)) return;
        g.stretchParents[Memory::Read32(a)] = a;
        const uint32_t moves = way(reach), round = moves + kStretchRest;
        const uint32_t at = (clock + 2 * round - 1) % (2 * round), step = at % round;
        const bool rest = step >= moves;
        const uint8_t turn = static_cast<uint8_t>(at / round);
        const uint16_t count = static_cast<uint16_t>(rest ? kStretchRest - (step - moves) : step);
        const uint32_t want = rest ? kStretchParentWait : kStretchParentMove;
        if (state == want && Memory::Read16(a + 986) == count && Memory::Read8(a + 989) == turn) return;
        if (state != want) PushState(a, want);
        Memory::WriteFloat32(a + 980, rest ? reach : static_cast<float>(step));
        Memory::Write16(a + 986, count);
        Memory::Write8(a + 989, turn);
        if (g.clockLogs++ < 60) OLOG("online: stretching mushrooms %u: put by the clock (%u: step %u of %u)\n", Memory::Read8(a + 988), clock, at, 2 * round);
        return;
    }
    const auto is = [state](const uint32_t (&all)[4]) { return std::find(std::begin(all), std::end(all), state) != std::end(all); };
    if (is(kStretchByParent)) {
        const uint32_t id = Memory::Read32(a + kStretchParentId);
        auto it = g.stretchParents.find(id);
        if (it == g.stretchParents.end() || !InRam(it->second) || Memory::Read32(it->second) != id || Profile(it->second) != kProfileStretchParent) return;
        const uint32_t parent = it->second;
        const bool up = ((Memory::Read8(a + 1326) ^ 1 ^ Memory::Read8(parent + 989)) & 1) != 0;
        const uint32_t want = kStretchByParent[(up ? 0 : 2) + (EnemyState(parent) == kStretchParentWait ? 1 : 0)];
        if (state != want) PushState(a, want);
        return;
    }
    if (!is(kStretchAlone)) return;
    const float reach = RdF(a + 1216), top = RdF(a + 1204), low = RdF(a + 1208);
    if (!(reach >= 0.0f && reach < 4000.0f)) return;
    const uint32_t moves = way(reach), half = moves + kStretchRest;
    const uint32_t at = (clock + 2 * half - 1 + (Memory::Read8(a + 1326) != 0 ? half : 0)) % (2 * half), step = at % half;
    const bool down = at >= half, rest = step >= moves;
    const uint32_t want = kStretchAlone[(down ? 2 : 0) + (rest ? 1 : 0)];
    const float y = rest ? (down ? low : top) : down ? top - static_cast<float>(step) : low + static_cast<float>(step);
    const uint16_t left = static_cast<uint16_t>(kStretchRest - (step - moves));
    if (state == want && (rest ? Memory::Read16(a + 1192) == left : std::fabs(RdF(a + kActPos + 4) - y) < 0.5f)) return;
    if (state != want) PushState(a, want);
    if (rest) { Memory::Write16(a + 1192, left); return; }   // (its place and width: as the state began)
    Memory::WriteFloat32(a + kActPos + 4, y);
    const float wide = RdF(a + 1196), narrow = RdF(a + 1200), from = down ? wide : narrow, to = down ? narrow : wide;
    const float gone = std::min(std::fabs(to - from), RdF(a + 1212) * static_cast<float>(step));
    Memory::WriteFloat32(a + 220, to > from ? from + gone : from - gone);
}
// A lift that goes up and down between two heights (AC_LIFT_RIDE_VMOVE: the ends at +1412 and +1416) steps by how far it
// is from the end it left (0x800C0260), slower near both. Put past an end by a little (brought to its runner's copy), that
// step turned round and grew with every frame: the lift left the course for good, in every game (2-4, the second area).
// It is kept between its ends, before each of its frames.
// (The same for the lift made of blocks that goes up and down, AC_LIFT_OBJBG_VMOVE: its ends at +39668. Those that go
// sideways keep their place in a field of their own, which nothing here writes.)
constexpr uint16_t kProfileRideLift = 457, kProfileBlockLift = 433;
void RideLiftInRange(uint32_t a) {
    const uint16_t p = Profile(a);
    if (p != kProfileRideLift && p != kProfileBlockLift) return;
    const uint32_t ends = a + (p == kProfileRideLift ? 1412u : 39668u);
    const float e0 = RdF(ends), e1 = RdF(ends + 4), y = RdF(a + kActPos + 4);
    if (!std::isfinite(e0) || !std::isfinite(e1) || e0 == e1) return;
    const float lo = std::min(e0, e1), hi = std::max(e0, e1);
    static std::unordered_set<uint32_t> seenInside;   // (by the actor's number: only one that has been between them)
    if (std::isfinite(y) && y >= lo && y <= hi) { if (seenInside.size() < 4096) seenInside.insert(Memory::Read32(a)); return; }
    if (seenInside.count(Memory::Read32(a)) == 0) return;
    Memory::WriteFloat32(a + kActPos + 4, !std::isfinite(y) ? lo : std::clamp(y, lo, hi));
    if (static int logs = 0; logs++ < 40) OLOG("online: lift %08X was past its end (%.1f, ends %.1f and %.1f): put back\n", a, y, e0, e1);
}
extern "C" void Online_ExecutePack(CpuContext* ctx) {
    const uint32_t a = ctx->gpr[3];
    if (g.active && g.inCourse && !g.coop && !g.offline && !g.tearingDown && InRam(a) && Memory::Read8(a + kBaseGroup) == 2 && Profile(a) == kProfileRandomSwitch) {
        HoldRandomSwitch(a);
    }
    if (g.active && g.inCourse && !g.coop && !g.offline && !g.tearingDown && InRam(a) && Memory::Read8(a + kBaseGroup) == 2) {
        CannonByClock(a);
        RideLiftInRange(a);
        if (Profile(a) == kProfileBeltNeedle) BeltByClock(a);
        if (IsStretch(a)) StretchByClock(a);
    }
    if (g.active && g.inCourse && !g.coop && !g.offline && !g.tearingDown && InRam(a) && Memory::Read8(a + kBaseGroup) == 2 && Profile(a) == kProfileIfSwitch) {
        RunIfSwitch(ctx, a);
        return;
    }
    if (!g.active || !g.inCourse || g.coop || g.tearingDown || !InRam(a) || Memory::Read8(a + kBaseGroup) != 2 ||
        Memory::Read8(a + kActKind) != kKindEnemy) {
        func_80162120(ctx);
        return;
    }
    const uint16_t profile = Profile(a);
    const bool plain = profile != kProfileItem && profile != kProfileYoshiEgg && profile != kProfileGoalPole && !IsDoor(a) &&
                       !IsBlock(a) && SyncKind(a) == 0;
    const uint32_t was = g.enemyTurn;
    g.enemyTurn = a;
    {
        // A Boo asks whether any player counted looks at it. Our own player always counted, the others only with it on
        // their screen: at the edge of one screen and off the other, one game had it looked at and the other not, and
        // it was shy in one and coming on in the other, or changed over and over as its runner's word came in (the giant
        // Boos of 8's ghost house).
        static std::unordered_map<uint16_t, bool> boo;
        auto b = boo.find(profile);
        if (b == boo.end()) b = boo.emplace(profile, ProfileName(profile).find("TERESA") != std::string::npos).first;
        uint8_t seeing = plain ? PuppetsSeeing(a) : 0;
        const uint8_t alive = Memory::Read8(kPlayersAlive);
        bool notUs = false;
        if (b->second && plain) {
            // The same players in every game: its runner (always, as its own player is in its game, however far the
            // Boo is: the check is only across, and a Boo a whole screen above was shy for its runner and coming on
            // in the other game, over and over), and whoever else has it on their screen.
            int runner = -1;
            if (auto k = g.flagToKey.find(Memory::Read32(a + kActSpawnFlag)); k != g.flagToKey.end()) {
                if (auto o = g.entityOwner.find(k->second); o != g.entityOwner.end() && o->second >= 0 && o->second != g.localSlot) {
                    runner = PuppetOfSlot(o->second);
                }
            }
            if (runner >= 0) {
                if (runner >= 1 && runner < 4) seeing |= static_cast<uint8_t>(TargetablePuppets() & (1u << runner));
                notUs = (alive & 1u) != 0 &&
                        !NearScreen(RdF(a + kActPos) + RdF(a + kActCenter), RdF(a + kActPos + 4) + RdF(a + kActCenter + 4), 24.0f);
            }
        }
        if (notUs) Memory::Write8(kPlayersAlive, static_cast<uint8_t>(alive & ~1u));
        {
            SeePuppets see(seeing);
            func_80162120(ctx);
        }
        if (notUs) Memory::Write8(kPlayersAlive, static_cast<uint8_t>(Memory::Read8(kPlayersAlive) | 1u));
    }
    g.enemyTurn = was;
}
REGISTER_NATIVE_FUNCTION_AS(0x80162120, Online_ExecutePack, "Online_ExecutePack_80162120");

// dActor_c::searchNearPlayer_Main(out, from): the nearest player to a place (also dEn_c::getPl_LRflag's).
extern "C" void func_80064790(CpuContext* ctx);
extern "C" void Online_SearchNearPlayerMain(CpuContext* ctx) {
    const uint32_t a = g.enemyTurn;
    const bool ask = g.active && g.inCourse && !g.coop && !g.tearingDown && a != 0 && InRam(a) && !IsDoor(a) && !IsBlock(a) &&
                     Profile(a) != kProfileItem;
    const uint8_t seeing = ask ? PuppetsSeeing(a) : 0;
    // On another player's screen and not on ours: not our player, however near. (On nobody's: the nearest of
    // all, as it is on its way out, and the game wants one.)
    const uint8_t alive = Memory::Read8(kPlayersAlive);
    const bool notUs = seeing != 0 && (alive & 1u) != 0 && !NearScreen(RdF(a + kActPos) + RdF(a + kActCenter),
                                                                       RdF(a + kActPos + 4) + RdF(a + kActCenter + 4), 24.0f);
    if (notUs) Memory::Write8(kPlayersAlive, static_cast<uint8_t>((alive & ~1u) | seeing));
    {
        SeePuppets see(notUs ? 0 : seeing);
        func_80064790(ctx);
    }
    if (notUs) Memory::Write8(kPlayersAlive, alive);
    if (g.enemyTurn != 0 && g.targetLogs < 60 && g.seq % 60 == 0 && InRam(ctx->gpr[3]) && ctx->gpr[3] != g.localPlayer) {
        ++g.targetLogs;
        OLOG("online: enemy profile %u goes by player %d, the nearest\n", Profile(g.enemyTurn),
             ServerSlotOfPuppet(PuppetIndex(ctx->gpr[3])) + 1);
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x80064790, Online_SearchNearPlayerMain, "Online_SearchNearPlayerMain_80064790");

// dActor_c::preExecute: the game stops everything but the player while it dies, enters a pipe or
// grows (dActor_c's execute-stop byte); online, with other players here, the course goes on for them,
// so it goes on here too: only our own player keeps the stop.
extern "C" void func_800643F0(CpuContext* ctx);
extern "C" void Online_ActorPreExecute(CpuContext* ctx) {
    g.execActor = ctx->gpr[3];
    g.sda = ctx->gpr[13];
    if (g.active && g.inCourse && !g.coop && Profile(ctx->gpr[3]) == kProfileDonut) DonutRiders(ctx->gpr[3]);
    if (g.active && g.inCourse && !g.coop && InRam(ctx->gpr[3])) {
        const uint16_t p = Profile(ctx->gpr[3]);
        if (p == kProfileScrew) ScrewRiders(ctx->gpr[3]);
        else if (p >= 573 && p <= 575 && !g.screws.empty()) ScrewPartRuns();
    }
    const uint32_t stopAt = ctx->gpr[13] - 22918;
    const uint8_t stop = g.active && g.inCourse ? Memory::Read8(stopAt) : 0;
    // A boss here: its intro and fight stop the actors (music, camera and arena change meanwhile); they
    // stay stopped, as for one player (going on, the intro ran during the music change and crashed
    // every player who came in after the first).
    const bool boss = g.courseFrames - g.bossFrame < 600u;
    if (stop == 0 || ctx->gpr[3] == g.localPlayer || boss) {
        if (boss && stop != 0 && g.stopLogs < 20 && stop != g.lastStop) {
            ++g.stopLogs;
            OLOG("online: the game stops actors (%02X) with a boss here: they stay stopped\n", stop);
        }
        if (boss) g.lastStop = stop;
        func_800643F0(ctx);
        return;
    }
    if (g.stopLogs < 20 && stop != g.lastStop) {
        ++g.stopLogs;
        OLOG("online: the game stops actors (%02X); online they go on\n", stop);
    }
    g.lastStop = stop;
    Memory::Write8(stopAt, 0);
    func_800643F0(ctx);
    Memory::Write8(stopAt, stop);
}
REGISTER_NATIVE_FUNCTION_AS(0x800643F0, Online_ActorPreExecute, "Online_ActorPreExecute_800643f0");

// sStateStateMgr_c<dActorMultiState_c,...>::changeState (r3 the manager, dActor_c +0x394): every enemy's
// move to another state ends here (dEn_c::changeState, dActorMultiState_c::changeState). An enemy's own move. A copy that follows another
// game's enemy goes into the states its runner reports (Online's follow), not into ones of its own: it
// decides by what it sees here (a player near: come out of its pipe, turn, run at them) and would do it
// at other times than its runner's, then be put back, and so on (moles in and out of their pipes, turning
// back and forth). Its own still: dying, hit, frozen (not shared states), our player's hits on it (which
// make it ours), bosses and blocks.
// Monty Moles only: a held change can leave the game's state runner going round (sStateMethod_c::
// executeStateMethod runs a state again while a change is pending): a Cheep Cheep held from turning
// (Newer's daEnPuku_c) hung the game.
extern "C" void func_800675D0(CpuContext* ctx);
// Dry Bones (daEnKaron_c, small and big): stomped (FumiStop: the big one's pause) or collapsed (Damage, Wait,
// GetUp), it goes back to the state it was in, which the game's own hits keep at +2116 as they put it there. A
// copy put there by another game's report was never hit here: nothing kept, a jump to 0 as the pause ended
// (the crash around big Dry Bones).
constexpr uint32_t kKaronWalk = 0x80B17588u, kKaronTurn = 0x80B175C8u, kKaronFumiStop = 0x80B17608u,
                   kKaronDamage = 0x80B17648u, kKaronWait = 0x80B17688u, kKaronGetUp = 0x80B176C8u;
constexpr uint32_t kKaronStateBefore = 2116;
extern "C" void Online_ActorChangeState(CpuContext* ctx) {
    const uint32_t actor = ctx->gpr[3] - kActStateMgr, to = ctx->gpr[4];
    if (to == 0) {   // no such state (one an enemy kept, never set here): it stays in the one it is in
        static uint32_t logs = 0;
        if (logs++ < 30) {
            OLOG("online: an enemy (profile %u) would go from %s to no state at all: it stays\n",
                 InRam(actor) ? Profile(actor) : 0, InRam(actor) ? StateName(EnemyState(actor)).c_str() : "?");
        }
        return;
    }
    if ((to == kKaronFumiStop || to == kKaronDamage || to == kKaronWait || to == kKaronGetUp) && InRam(actor) &&
        Memory::Read32(actor + kKaronStateBefore) == 0) {
        const uint32_t from = EnemyState(actor);
        Memory::Write32(actor + kKaronStateBefore, from == kKaronTurn ? kKaronTurn : kKaronWalk);
        static uint32_t logs = 0;
        if (logs++ < 30) {
            OLOG("online: Dry Bones (profile %u) %s -> %s, not hit here: it goes on as before after\n", Profile(actor),
                 StateName(from).c_str(), StateName(to).c_str());
        }
    }
    if (g.active && g.inCourse && !g.applyingRemote && g.localSlot >= 0 && InRam(actor) && InRam(to) &&
        Memory::Read8(actor + kActKind) == kKindEnemy && Profile(actor) == kProfileMontyMole) {
        const uint32_t flag = Memory::Read32(actor + kActSpawnFlag);
        auto a = g.flagToActor.find(flag);
        auto k = InRam(flag) && a != g.flagToActor.end() && a->second == actor ? g.flagToKey.find(flag) : g.flagToKey.end();
        if (k != g.flagToKey.end()) {
            const uint64_t key = k->second;
            auto own = g.entityOwner.find(key);
            auto rep = g.lastReportSeq.find(key);
            auto touch = g.localTouch.find(actor);
            const bool followed = own != g.entityOwner.end() && own->second >= 0 && own->second != g.localSlot &&
                                  rep != g.lastReportSeq.end() && g.seq - rep->second < 45;
            const bool touched = touch != g.localTouch.end() && g.seq - touch->second < 20;
            // (one just being made sets its first state: always)
            const uint32_t now = followed && !touched ? EnemyState(actor) : 0;
            if (followed && !touched && now != 0 && StateShared(now) && StateShared(to) && !IceState(to) && !IsBoss(actor) && !IsBlock(actor) &&
                !HeldByUs(actor) && g.killed.count(key) == 0) {
                if (g.heldStateLogs++ < 60) {
                    OLOG("online: enemy %012llX (profile %u) would go %s -> %s by itself: its runner (player %d) decides\n",
                         static_cast<unsigned long long>(key), Profile(actor), StateName(EnemyState(actor)).c_str(),
                         StateName(to).c_str(), own->second + 1);
                }
                return;
            }
        }
    }
    func_800675D0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x800675D0, Online_ActorChangeState, "Online_ActorChangeState_800675d0");

// daYoshi_c::fn_8014eb70(player, n): a player gets on this Yoshi (landing on it: dAcPy_c::ccCheckStamp;
// brought into the area: createYoshi); 0 when they cannot. A Yoshi another player rides cannot be got
// on (one Yoshi, one rider): refused here, before the jump onto it starts (setRideOnYoshi, later, is
// too late: the player is already jumping on and changing its animations). The player bounces off,
// as off a couch co-op player's Yoshi.
extern "C" void func_8014EA30(CpuContext* ctx);
extern "C" void Online_YoshiRideOn(CpuContext* ctx) {
    if (g.active && g.inCourse && !g.coop) {
        auto yk = g.yoshiKeys.find(ctx->gpr[3]);
        if (yk != g.yoshiKeys.end() && RiddenElsewhere(yk->second)) {
            if (g.stopLogs < 40) {
                ++g.stopLogs;
                OLOG("online: Yoshi %012llX is player %d's to ride: no getting on (%s)\n",
                     static_cast<unsigned long long>(yk->second), g.yoshiRemoteSlot[yk->second] + 1,
                     ctx->gpr[4] == g.localPlayer ? "us" : "a stand-in");
            }
            ctx->gpr[3] = 0;
            return;
        }
    }
    func_8014EA30(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x8014EA30, Online_YoshiRideOn, "Online_YoshiRideOn_8014ea30");

// Into a pipe on a Yoshi with something in its mouth (another player, swallowed: in its own game it
// goes on in the course, and would be lost in the pipe, its player dying): not while the mouth is full.
// daYoshi_c::isEnableDokanInStatus (the Yoshi goes in, its rider with it) and dAcPy_c's (on a Yoshi).
// (Its model's mouth, +660 = 2 once something is in it: the cheeks bit, +380 bit 8, is set at other
// times too, with nothing eaten.)
bool YoshiMouthFull(uint32_t yoshi) {
    if (!InRam(yoshi)) return false;
    const uint32_t mdl = Memory::Read32(yoshi + kYoshiMdl);
    return InRam(mdl) && Memory::Read32(mdl + kYoshiMdlMouth) == kYoshiMouthIn;
}
// ...with another player in it. (An enemy, a shell, a fruit in its mouth goes into the pipe with it, as in
// couch co-op: any mouthful kept it out.)
bool YoshiHoldsPlayer(uint32_t yoshi) {
    if (!YoshiMouthFull(yoshi)) return false;
    auto yk = g.yoshiKeys.find(yoshi);
    if (yk == g.yoshiKeys.end()) return false;
    for (int i = 1; i < kMaxPlayers; ++i) {
        if (g.weAte[i] == yk->second) return true;
    }
    return false;
}
void PipeRefused(const char* who) {
    if (g.pipeRefuseLogs++ < 10) OLOG("online: no pipe for %s: another player in Yoshi's mouth\n", who);
}
extern "C" void func_80152C80(CpuContext* ctx);
extern "C" void Online_YoshiDokanEnable(CpuContext* ctx) {
    if (g.active && g.inCourse && !g.coop && YoshiHoldsPlayer(ctx->gpr[3])) {
        PipeRefused("the Yoshi");
        ctx->gpr[3] = 0;
        return;
    }
    func_80152C80(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80152C80, Online_YoshiDokanEnable, "Online_YoshiDokanEnable_80152c80");
extern "C" void func_80140A30(CpuContext* ctx);
extern "C" void Online_PyDokanEnable(CpuContext* ctx) {
    if (g.active && g.inCourse && !g.coop && ctx->gpr[3] == g.localPlayer && YoshiHoldsPlayer(RideYoshi(g.localPlayer))) {
        PipeRefused("us");
        ctx->gpr[3] = 0;
        return;
    }
    func_80140A30(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80140A30, Online_PyDokanEnable, "Online_PyDokanEnable_80140a30");

// dAcPy_c::setRideOnYoshi: not onto a Yoshi another player rides (one Yoshi, one rider).
extern "C" void func_801399A0(CpuContext* ctx);
extern "C" void Online_SetRideOnYoshi(CpuContext* ctx) {
    if (g.active && g.inCourse && ctx->gpr[3] == g.localPlayer) {
        auto yk = g.yoshiKeys.find(ctx->gpr[4]);
        if (yk != g.yoshiKeys.end() && RiddenElsewhere(yk->second)) {
            if (g.stopLogs < 40) {
                ++g.stopLogs;
                OLOG("online: Yoshi %012llX is player %d's to ride: not getting on\n",
                     static_cast<unsigned long long>(yk->second), g.yoshiRemoteSlot[yk->second] + 1);
            }
            return;
        }
    }
    func_801399A0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x801399A0, Online_SetRideOnYoshi, "Online_SetRideOnYoshi_801399a0");

extern "C" void Online_SetDemoGoal(CpuContext* ctx) {
    if (g.active && g.inCourse && PuppetIndex(ctx->gpr[3]) >= 0) {
        // Another player's stand-in at our flagpole: its own game does its goal; ours stays ours.
        OLOG("online: puppet %d at our flagpole: not its goal here\n", PuppetIndex(ctx->gpr[3]));
        ctx->gpr[3] = 0;
        return;
    }
    if (g.active && g.inCourse && InRam(ctx->gpr[4])) {
        OLOG("online: %s at the flagpole %.0f,%.0f (lr %08X)\n", ctx->gpr[3] == g.localPlayer ? "we are" : "puppet/other is",
             RdF(ctx->gpr[4]), RdF(ctx->gpr[4] + 4), ctx->lr);
    }
    if (g.active && g.inCourse && !g.cleared && ctx->gpr[3] == g.localPlayer) {
        g.cleared = true;
        Event e;
        e.type = kEvClear;
        e.course = g.course;
        OnlineClient::SendEvent(e);
    }
    func_80050E60(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80050E60, Online_SetDemoGoal, "Online_SetDemoGoal_80050e60");

// A shot its runner's game told of that our copy of the enemy has not thrown (it was off our screen, or did not get to
// it): made here from that word, where and as it was made there. And one ours threw that its runner's never did: gone
// (fire and ice: nothing holds on to those).
constexpr uint32_t kThrownLate = 12, kThrownLateRock = 50, kThrownStray = 50;
void ThrownTick() {
    if (g.traceProfile >= 4 && g.seq % 15 == 0 && InRam(g.localPlayer)) {   // testing: where our player and our screen are
        if (const uint32_t param = Memory::Read32(kBgParameter); InRam(param)) {
            OLOG("online: at %lld %.0f %.0f screen %.0f %.0f %.0f %.0f\n", WallMs(), RdF(g.localPlayer + kActPos), RdF(g.localPlayer + kActPos + 4),
                 RdF(param + 0x38), RdF(param + 0x3C), RdF(param + 0x40), RdF(param + 0x44));
        }
    }
    for (size_t i = 0; i < g.rockKeys.size();) {
        const Game::RockKey r = g.rockKeys[i];
        // (A Spike's ball: our Spike takes it out and holds it up first, for longer. Never made here, it was missing
        // for its whole way in 6 of 30 cases with four players in 9-3.)
        if (g.seq - r.seq < (r.profile == 374 ? kThrownLateRock : kThrownLate)) { ++i; continue; }
        g.rockKeys.erase(g.rockKeys.begin() + i);
        if (g.seq - r.seq > 240 || (r.profile != 374 && !IsThrownShot(r.profile)) || DropLives(r.key) || g.killed.count(r.key) != 0 ||
            r.ev.course != g.course || (r.ev.a >> 24) != g.area || (r.x == 0.0f && r.y == 0.0f)) continue;
        GuestCall call;
        const uint32_t pos = call.Scratch(0), ang = call.Scratch(16);
        Memory::Write32(pos, r.ev.d);
        Memory::Write32(pos + 4, r.ev.e);
        Memory::Write32(pos + 8, r.ev.f);
        Memory::Write16(ang, 0);
        Memory::Write16(ang + 2, static_cast<uint16_t>(r.ev.g >> 16));
        Memory::Write16(ang + 4, static_cast<uint16_t>(r.ev.g));
        call.c->gpr[3] = r.profile;
        call.c->gpr[4] = r.ev.c;
        call.c->gpr[5] = pos;
        call.c->gpr[6] = r.ev.g != 0 ? ang : 0;
        call.c->gpr[7] = r.ev.a & 0xFF;
        const bool was = g.applyingRemote;
        g.applyingRemote = true;
        const uint32_t actor = call.Run(kFnConstruct);
        g.applyingRemote = was;
        const bool shared = InRam(actor) && ShareDrop(r.key, actor);
        if (shared) {
            g.entityOwner[r.key] = r.slot;
            if (g.madeShots.size() > 32) g.madeShots.erase(g.madeShots.begin());
            g.madeShots.push_back({r.key, g.seq, r.profile, r.tag});
        }
        if (g.traceProfile >= 4 || g.thrownLogs++ < 40) {
            OLOG("online: %s %012llX of player %d not thrown here: made from their word at %.0f,%.0f%s\n", ProfileName(r.profile).c_str(),
                 static_cast<unsigned long long>(r.key), r.slot + 1, r.x, r.y, shared ? "" : " (failed)");
        }
    }
    // What was made here from its runner's word, and its runner has not told of for two seconds: gone there, so gone here
    // (ours may never have got going: nothing here threw it).
    for (size_t i = 0; i < g.madeShots.size();) {
        const auto m = g.madeShots[i];
        if (g.seq - m.seq < 150) { ++i; continue; }
        auto told = g.lastReportSeq.find(m.key);
        if (told != g.lastReportSeq.end() && g.seq - told->second < 120) { ++i; continue; }
        g.madeShots.erase(g.madeShots.begin() + i);
        auto own = g.entityOwner.find(m.key);
        auto f = g.keyToFlag.find(m.key);
        auto a = f == g.keyToFlag.end() ? g.flagToActor.end() : g.flagToActor.find(f->second);
        if (a == g.flagToActor.end() || !InRam(a->second) || (own != g.entityOwner.end() && own->second == g.localSlot) || !IsThrownShot(Profile(a->second))) continue;
        if (g.traceProfile >= 4 || g.thrownLogs++ < 40) {
            OLOG("online: %s %012llX made from its runner's word, not told of any more: gone\n", ProfileName(Profile(a->second)).c_str(),
                 static_cast<unsigned long long>(m.key));
        }
        const bool was = g.applyingRemote;
        g.applyingRemote = true;
        GuestCall del;
        del.c->gpr[3] = a->second;
        del.Run(kFnDeleteRequest);
        g.applyingRemote = was;
    }
    for (size_t i = 0; i < g.rocksWaiting.size();) {
        const Game::RockWaiting w = g.rocksWaiting[i];
        if (g.seq - w.seq < kThrownStray) { ++i; continue; }
        g.rocksWaiting.erase(g.rocksWaiting.begin() + i);
        if (!InRam(w.actor) || Memory::Read32(w.actor) != w.id) continue;
        const uint16_t profile = Profile(w.actor);
        if (profile != 106 && profile != 107 && profile != 118) continue;
        if (g.traceProfile >= 4 || g.thrownLogs++ < 40) {
            OLOG("online: %s thrown here at %.0f,%.0f, never by its runner: gone\n", ProfileName(profile).c_str(), RdF(w.actor + kActPos), RdF(w.actor + kActPos + 4));
        }
        const bool was = g.applyingRemote;
        g.applyingRemote = true;
        GuestCall del;
        del.c->gpr[3] = w.actor;
        del.Run(kFnDeleteRequest);
        g.applyingRemote = was;
    }
}

// A player who came into the area after one of our spawners let something out never heard of it (the word of it is only
// passed on as it happens; nor does a game take it in its first 30 frames of the course), and what is made as it is let
// out is not made from reports: a crate on 8-7's river was in one of four games only, for all its 33 seconds. Told again
// to everyone a second and three seconds after a player shows up here (who has it already does nothing).
void DropResendTick(const OnlineClient::View& view) {
    for (int i = 0; i < kMaxPlayers; ++i) {
        bool here = false;
        if (i != view.localSlot && view.peers[i].connected && view.peers[i].samples != 0) {
            const PlayerState& st = view.peers[i].recent[0].state;
            here = st.course == g.course && st.area == g.area && OnlineClient::NowMs() - view.peers[i].recent[0].arrivedMs < 3000.0;
        }
        if (here && !g_dropPeerHere[i]) { g_dropResendAt[i][0] = g.seq + 60; g_dropResendAt[i][1] = g.seq + 180; }
        g_dropPeerHere[i] = here;
        for (uint32_t& at : g_dropResendAt[i]) {
            if (at == 0 || g.seq < at) continue;
            at = 0;
            if (!here) continue;
            int told = 0;
            for (auto it = g_ownDropEvents.begin(); it != g_ownDropEvents.end();) {
                if (!DropLives(it->first) || g.killed.count(it->first) != 0) { it = g_ownDropEvents.erase(it); continue; }
                auto own = g.entityOwner.find(it->first);
                if (own != g.entityOwner.end() && own->second == g.localSlot) {   // (what we run: one game tells)
                    OnlineClient::SendEvent(it->second);
                    ++told;
                }
                ++it;
            }
            if (told != 0) OLOG("online: player %d came into the area: told again of %d things our spawners let out\n", i + 1, told);
        }
    }
}

// A Spike's ball made here by a Spike another game runs: it is that game's ball, by the key that game told (ApplyDrop).
void PairRock(uint32_t rock, uint16_t tag = 0) {
    int best = -1;
    float bestD = 200.0f;
    for (size_t i = 0; i < g.rockKeys.size(); ++i) {
        const Game::RockKey& r = g.rockKeys[i];
        if (g.seq - r.seq > 240 || r.profile != Profile(rock) || DropLives(r.key) || g.killed.count(r.key) != 0 || !SameThrower(r.tag, tag)) continue;
        const float d = std::hypot(RdF(rock + kActPos) - r.x, RdF(rock + kActPos + 4) - r.y);
        if (d < bestD) { bestD = d; best = static_cast<int>(i); }
    }
    if (best < 0) {
        // Made here from its runner's word a moment ago (ours was late): ours is that one from now on, the other goes.
        for (size_t i = 0; i < g.madeShots.size(); ++i) {
            const Game::MadeShot m = g.madeShots[i];
            if (g.seq - m.seq > 90 || m.profile != Profile(rock) || !SameThrower(m.tag, tag)) continue;
            auto f = g.keyToFlag.find(m.key);
            auto a = f == g.keyToFlag.end() ? g.flagToActor.end() : g.flagToActor.find(f->second);
            if (a == g.flagToActor.end() || !InRam(a->second) || Profile(a->second) != m.profile) continue;
            const uint32_t other = a->second;
            if (std::hypot(RdF(rock + kActPos) - RdF(other + kActPos), RdF(rock + kActPos + 4) - RdF(other + kActPos + 4)) > 240.0f) continue;
            g.madeShots.erase(g.madeShots.begin() + i);
            Memory::Write32(other + kActSpawnFlag, 0);
            Memory::Write32(rock + kActSpawnFlag, f->second);
            a->second = rock;
            const bool was = g.applyingRemote;
            g.applyingRemote = true;
            GuestCall del;
            del.c->gpr[3] = other;
            del.Run(kFnDeleteRequest);
            g.applyingRemote = was;
            if (g.traceProfile >= 4 || g.thrownLogs++ < 40) OLOG("online: the shot here (late) takes the place of the one made for %012llX\n", static_cast<unsigned long long>(m.key));
            return;
        }
        if (g.rocksWaiting.size() > 32) g.rocksWaiting.erase(g.rocksWaiting.begin());
        g.rocksWaiting.push_back({rock, Memory::Read32(rock), g.seq, tag});
        return;
    }
    const Game::RockKey r = g.rockKeys[best];
    g.rockKeys.erase(g.rockKeys.begin() + best);
    const bool shared = ShareDrop(r.key, rock);
    if (shared) g.entityOwner[r.key] = r.slot;
    if (g.traceProfile >= 4 || g.rockLogs++ < 40) OLOG("online: the shot here is player %d's %012llX%s\n", r.slot + 1, static_cast<unsigned long long>(r.key), shared ? "" : " (not followed)");
}
// Whether this game runs a course sprite (nobody else here, or it is ours by the others' word too).
bool RunsSprite(uint32_t actor) {
    if (!OthersInCourse()) return true;
    auto k = g.flagToKey.find(Memory::Read32(actor + kActSpawnFlag));
    if (k == g.flagToKey.end()) return true;
    auto own = g.entityOwner.find(k->second);
    if (own != g.entityOwner.end() && own->second >= 0) return own->second == g.localSlot;
    OnlineClient::View view;   // (nobody has said yet: the nearest player's, as every game works it out)
    OnlineClient::GetView(view);
    return EntityOwner(k->second, RdF(actor + kActPos), RdF(actor + kActPos + 4), view) == view.localSlot;
}

// An item made in the course by this game (out of a block...): the others get the same one.
extern "C" void Online_Construct(CpuContext* ctx) {
    const uint16_t profile = static_cast<uint16_t>(ctx->gpr[3]);
    const bool watch = g.active && g.inCourse && !g.applyingRemote && g.spriteDepth == 0 && !g.tearingDown &&
                       (profile == kProfileItem || profile == kProfileYoshiEgg) && g.courseFrames > 30 && g.localSlot >= 0;
    const bool shot = g.active && g.inCourse && !g.applyingRemote && !g.tearingDown && g.localSlot >= 0 &&
                      ((profile == kProfileFireBall && ctx->lr == kFireBallCaller) ||
                       (profile == kProfileIceBall && ctx->lr == kIceBallCaller) ||
                       (profile == kProfileHammer && ctx->lr == kHammerCaller));
    const bool yoshi = g.active && g.inCourse && !g.applyingRemote && !g.tearingDown && profile == kProfileYoshi &&
                       g.localSlot >= 0;
    if (yoshi && InRam(g.execActor) && Profile(g.execActor) == kProfileYoshiEgg) {
        // Hatching here after it did in another game: in the colour it has there (each picks one at random).
        if (auto net = g.actorToNet.find(g.execActor); net != g.actorToNet.end()) {
            auto there = g.yoshiThere.find(kYoshiKeyTag | (net->second & 0x00FFFFFFFFFFFFFFull));
            if (there != g.yoshiThere.end()) ctx->gpr[4] = there->second;
        }
    }
    const uint32_t settings = ctx->gpr[4], posPtr = ctx->gpr[5], layer = ctx->gpr[7];
    const uint32_t caller = ctx->lr;
    if (profile == kProfileCarShot && caller > 0x80E31188u && caller < 0x80E31438u && g.active && g.inCourse && !g.coop && !g.applyingRemote &&
        !g.tearingDown && g.localSlot >= 0 && InRam(ctx->gpr[30]) && ctx->gpr[30] == OurCarSeat()) {   // our clown car fires (r30: the car)
        Event e;
        e.type = kEvShot;   // live only
        e.course = g.course;
        e.a = static_cast<uint32_t>(g.area) << 24;
        e.b = kProfileCarShot;
        e.c = Memory::Read8(ctx->gpr[30] + 840) != 0 ? 1u : 0u;
        e.d = Memory::Read32(posPtr);
        e.e = Memory::Read32(posPtr + 4);
        OnlineClient::SendEvent(e);
        if (g.shotLogs++ < 30) OLOG("online: our clown car fires: told\n");
    }
    const int drop0 = g.active && g.inCourse && !g.coop && !g.offline && !g.applyingRemote && !g.tearingDown && g.localSlot >= 0 && InRam(g.execActor)
                         ? DropKindOf(Profile(g.execActor), profile) : -1;
    // A big Goomba splits as it is stepped on, in whatever was running then (the player, its stand-in): the Goomba it
    // came from is the one of twice the size right at that place.
    // (Put into its runner's state, an enemy may throw or split right then: that is its own doing, as any other time.)
    const bool byPush = g.applyingRemote && InRam(g.pushingState) && ThrownBy(Profile(g.pushingState), profile);
    const bool ownDoing = !g.applyingRemote || byPush;
    uint32_t thrower = byPush ? g.pushingState : g.execActor;
    if (drop0 < 0 && (profile == 290 || profile == 51) && g.active && g.inCourse && !g.coop && !g.offline && !g.applyingRemote && !g.tearingDown &&
        g.localSlot >= 0 && InMem(posPtr) && !(InRam(thrower) && ThrownBy(Profile(thrower), profile))) {
        const float x = RdF(posPtr), y = RdF(posPtr + 4);
        float best = 48.0f;
        thrower = 0;
        for (const auto& [flag, a] : g.flagToActor) {
            if (!InRam(a) || Memory::Read32(a + kActSpawnFlag) != flag || !ThrownBy(Profile(a), profile)) continue;
            const float d = std::hypot(RdF(a + kActPos) - x, RdF(a + kActPos + 4) - y);
            if (d < best) { best = d; thrower = a; }
        }
    }
    const int drop = drop0 >= 0 || !g.active || !g.inCourse || g.coop || g.offline || !ownDoing || g.tearingDown || g.localSlot < 0 || !InRam(thrower) ||
                             !ThrownBy(Profile(thrower), profile) || g.flagToKey.count(Memory::Read32(thrower + kActSpawnFlag)) == 0
                         ? drop0 : kThrownKind;
    MadeDrop how;
    uint64_t shotKey = 0;
    if (IsCannonKind(drop)) {
        shotKey = CannonShotKey(drop, g.execActor);
        if (ShotHere(shotKey, false) != 0) {   // (here already, by another game's word of it)
            ctx->gpr[3] = 0;
            return;
        }
        while (g.ownShots.count(shotKey) != 0 && DropLives(shotKey)) shotKey += 0x10000;   // (a second one in the same frame)
    }
    if (drop >= 0) {
        if (!IsCannonKind(drop) && !PairsWithRunner(drop) && OthersInCourse() && (drop == 0 ? DropsElsewhere() : DropsElsewhereOf(drop, g.execActor))) {
            ctx->gpr[3] = 0;   // (none made: the spawner asks again the next frame, or the next time)
            return;
        }
        how.settings = settings;
        if (InMem(posPtr)) for (uint32_t i = 0; i < 3; ++i) how.at[i] = Memory::Read32(posPtr + 4 * i);
        if (InMem(ctx->gpr[6])) how.angle = static_cast<uint32_t>(Memory::Read16(ctx->gpr[6] + 2)) << 16 | Memory::Read16(ctx->gpr[6] + 4);
        how.layer = layer;
        if (drop == kThrownKind) how.tag = ThrowerTag(thrower);
    }
    const bool bowsers = (profile == kProfileBowserRock || profile == kProfileBowserFire) && g.active && g.inCourse && !g.coop && !g.offline &&
                         !g.applyingRemote && !g.tearingDown && g.localSlot >= 0 && g.othersHere && InRam(g.execActor) &&
                         Memory::Read32(g.execActor + 0x60) == kCaptainBowserVt;
    if (bowsers) {
        auto k = g.flagToKey.find(Memory::Read32(g.execActor + kActSpawnFlag));
        auto own = k == g.flagToKey.end() ? g.entityOwner.end() : g.entityOwner.find(k->second);
        if (own != g.entityOwner.end() && own->second >= 0 && own->second != g.localSlot) {
            ctx->gpr[3] = 0;   // (his runner's game throws: ApplyThrow. He does nothing with what he gets back)
            return;
        }
    }
    if (ctx->lr > 0x80E3CECCu && ctx->lr < 0x80E3D054u && g.active && g.inCourse && !g.coop && !g.offline && g.meteorKey != 0 && g.seq - g.meteorAt <= 2 &&
        !g.meteorsOpened.insert(g.meteorKey).second) {   // a meteor's bubble or coins, once (it does nothing with what it gets back)
        ctx->gpr[3] = 0;
        return;
    }
    func_80064610(ctx);
    if (bowsers && InRam(ctx->gpr[3])) g.throwsToTell.push_back({Memory::Read32(ctx->gpr[3]), settings, profile, 0, 0, 0, 0, g.seq});
    if (PairsWithRunner(drop) && InRam(ctx->gpr[3]) && !RunsSprite(thrower)) PairRock(ctx->gpr[3], drop == kThrownKind ? ThrowerTag(thrower) : 0);
    else if (drop >= 0 && InRam(ctx->gpr[3])) ShareOwnDrop(ctx->gpr[3], drop, how, shotKey);
    if (profile == kProfileRevivalBubble && g.active && g.inCourse && !g.coop && !g.offline && !g.tearingDown &&
        (settings & 0xF00) != 0 && InRam(ctx->gpr[3])) {
        // A bubble with an item in it floats about inside each game's own screen: shared as an enemy is, by what made it
        // (it has no flag of its own).
        uint64_t key = 0;
        if (g.meteorKey != 0 && g.seq - g.meteorAt <= 2) {
            key = SpriteKey(g.area, 171, static_cast<uint16_t>(g.meteorKey >> 16), static_cast<uint16_t>(g.meteorKey));
            g.meteorKey = 0;
        }
        const bool shared = key != 0 && g.keyToFlag.count(key) == 0 && g.killed.count(key) == 0 && ShareDrop(key, ctx->gpr[3]);
        if (g.dropLogs++ < 60) {
            OLOG("online: item bubble %012llX (%08X) by profile %u (lr %08X, sprite %d) at %.0f,%.0f: %s\n", static_cast<unsigned long long>(key), settings,
                 InRam(g.execActor) ? Profile(g.execActor) : 0, caller, g.spriteDepth, RdF(ctx->gpr[3] + kActPos), RdF(ctx->gpr[3] + kActPos + 4), shared ? "shared" : "as it is");
        }
    }
    if (g.active && g.inCourse && profile == kProfileBounce && g.blockHitDepth > 0 && InRam(ctx->gpr[3])) {
        (g.replayingBlock ? g.playedBounces : g.ownBounces)[g.hitTile] = {ctx->gpr[3], Memory::Read32(ctx->gpr[3]), g.seq};
        if (g.bounceLogs++ < 80) {
            OLOG("online: block %u,%u bounces (%s hit, settings %08X)\n", g.hitTile >> 16, g.hitTile & 0xFFFF,
                 g.replayingBlock ? "another player's" : "our", settings);
        }
    }
    if (g.active && g.inCourse && InRam(ctx->gpr[3]) &&
        (g.replayingBlock || (profile == kProfileCoinJump && InRam(g.execActor) && [&] {
             auto rd = g.remoteDrivenAt.find(InRam(g.execActor) ? Memory::Read32(g.execActor) : 0);
             return rd != g.remoteDrivenAt.end() && g.seq - rd->second < 240;
         }()))) {
        // Out of another player's block hit played here: an item or coin is theirs (sent from their game);
        // the bounce itself stays, and what it lets out later goes too.
        const uint32_t made = ctx->gpr[3];
        if (profile == kProfileItem || profile == kProfileYoshiEgg || profile == kProfileCoinJump ||
            profile == kProfileBlockOneUp || profile == kProfileBlockCoin) {
            ODBG("online: profile %u out of another player's block hit: theirs\n", profile);
            GuestCall del;
            del.c->gpr[3] = made;
            del.c->gpr[4] = 1;
            const bool was = g.applyingRemote;
            g.applyingRemote = true;
            del.Run(kFnDeleteActor);
            g.applyingRemote = was;
            return;   // (the caller still has it this frame: it goes at the frame's end)
        }
        if (InRam(made)) g.remoteDrivenAt[Memory::Read32(made)] = g.seq;
        ODBG("online: block hit played here made profile %u (%08X)\n", profile, made);
        return;
    }
    if (shot && InRam(ctx->gpr[3])) {   // this player's fireball, ice ball or hammer: the others see it too
        Event e;
        e.type = kEvShot;
        e.course = g.course;
        e.a = static_cast<uint32_t>(g.area) << 24;
        e.b = profile;
        e.c = settings;
        e.d = Memory::Read32(ctx->gpr[3] + kActPos);
        e.e = Memory::Read32(ctx->gpr[3] + kActPos + 4);
        OnlineClient::SendEvent(e);
    }
    if (yoshi && InRam(ctx->gpr[3])) {
        // Out of an egg (every game hatches its copy of it): the egg's key; else (brought into the
        // course) a key of this game's own.
        const uint32_t made = ctx->gpr[3];
        uint64_t key = 0;
        // The egg it hatched from: the one running now (the Yoshi is made in its execute). Else the
        // nearest egg right there whose Yoshi is not made yet. Never one another Yoshi has (a Yoshi made
        // next to someone's egg took that egg's key: two Yoshis as one, one of them never seen elsewhere).
        auto taken = [&](uint64_t k) {
            auto y = g.yoshis.find(k);
            return (y != g.yoshis.end() && InRam(y->second)) || g.killed.count(k) != 0;
        };
        auto ex = g.actorToNet.find(g.execActor);
        if (InRam(g.execActor) && Profile(g.execActor) == kProfileYoshiEgg && ex != g.actorToNet.end()) {
            const uint64_t k = kYoshiKeyTag | (ex->second & 0x00FFFFFFFFFFFFFFull);
            if (!taken(k)) key = k;
        }
        float best = 40.0f;
        for (const auto& [k, item] : g.netItems) {
            if (key != 0) break;
            if (item.profile != kProfileYoshiEgg || !InRam(item.actor)) continue;
            const uint64_t yk = kYoshiKeyTag | (k & 0x00FFFFFFFFFFFFFFull);
            if (taken(yk)) continue;
            const float d = std::hypot(RdF(item.actor + kActPos) - RdF(made + kActPos),
                                       RdF(item.actor + kActPos + 4) - RdF(made + kActPos + 4));
            if (d < best) { best = d; key = yk; }
        }
        if (key == 0) key = kYoshiKeyTag | (static_cast<uint64_t>(g.localSlot & 0xFF) << 32) | (0x800000u | (++g.yoshiCounter & 0x7FFFFF));
        if (g.killed.count(key) == 0) {
            RegisterYoshi(key, made, settings);
            OLOG("online: Yoshi %012llX here (settings %08X) at %.0f,%.0f, from %08X\n", static_cast<unsigned long long>(key),
                 settings, RdF(made + kActPos), RdF(made + kActPos + 4), caller);
        }
    }
    if (g.traceProfile == 2 && g.inCourse) {   // testing: what gets made, by whom
        static std::unordered_set<uint64_t> seen;
        if (seen.insert((static_cast<uint64_t>(profile) << 32) | caller).second) {
            OLOG("online: made profile %u settings %08X from %08X at %.0f,%.0f\n", profile, settings, caller,
                 InRam(posPtr) ? RdF(posPtr) : 0.0f, InRam(posPtr) ? RdF(posPtr + 4) : 0.0f);
        }
    }
    if (!watch) return;
    const uint32_t actor = ctx->gpr[3];
    if (!InRam(actor)) return;
    {
        // The red coins' reward goes by each player's own state (mushroom, flower, 1-up): every game makes its
        // own when its count is full, and it is that player's alone.
        const uint16_t by = InRam(g.execActor) ? Profile(g.execActor) : 0;
        if (by == kProfileRedCoin || by == kProfileRedRing || (g.redTakenSeq != 0 && g.seq - g.redTakenSeq <= 3)) {
            OLOG("online: red coin reward (settings %08X, made by profile %u): this player's own\n", settings, by);
            return;
        }
        ODBG("online: item made while profile %u runs (from %08X)\n", by, caller);
        auto rd = g.remoteDrivenAt.find(InRam(g.execActor) ? Memory::Read32(g.execActor) : 0);
        if (rd != g.remoteDrivenAt.end() && g.seq - rd->second < 240) {
            if (g.echoItemLogs++ < 20) {
                OLOG("online: item out of profile %u hit in another game (settings %08X): theirs comes from there\n", by,
                     settings);
            }
            GuestCall call;
            call.c->gpr[3] = actor;
            call.c->gpr[4] = 1;
            g.applyingRemote = true;
            call.Run(kFnDeleteActor);
            g.applyingRemote = false;
            return;
        }
    }
    const uint32_t sxBits = InRam(posPtr) ? Memory::Read32(posPtr) : Memory::Read32(actor + kActPos);
    const uint32_t syBits = InRam(posPtr) ? Memory::Read32(posPtr + 4) : Memory::Read32(actor + kActPos + 4);
    float sx, sy;
    std::memcpy(&sx, &sxBits, 4);
    std::memcpy(&sy, &syBits, 4);
    if (!BlockRace(g.localSlot, profile, sx, sy)) {   // another player's came out of it first: theirs only
        GuestCall call;
        call.c->gpr[3] = actor;
        call.c->gpr[4] = 1;
        g.applyingRemote = true;
        call.Run(kFnDeleteActor);
        g.applyingRemote = false;
        return;
    }
    const uint32_t number = ++g.itemCounter & 0xFFFFFF;
    const uint64_t key = ItemKey(g.localSlot, number);
    g.netItems[key] = {actor, g.localSlot, g.seq, profile, sx, sy};
    g.actorToNet[actor] = key;
    Event e;
    e.type = kEvSpawn;
    e.course = g.course;
    e.a = (static_cast<uint32_t>(g.area) << 24) | number;
    e.b = (static_cast<uint32_t>(profile) << 16) | (layer & 0xFF);
    e.c = settings;
    e.d = InRam(posPtr) ? Memory::Read32(posPtr) : Memory::Read32(actor + kActPos);
    e.e = InRam(posPtr) ? Memory::Read32(posPtr + 4) : Memory::Read32(actor + kActPos + 4);
    if (profile == kProfileYoshiEgg && Memory::Read32(actor + kEggColour) < 10) e.f = Memory::Read32(actor + kEggColour) + 1;
    OnlineClient::SendEvent(e);
    ++g.sentItems;
    ODBG("online: item %u out (settings %08X) at %.0f,%.0f\n", number, settings, RdF(actor + kActPos), RdF(actor + kActPos + 4));
}
REGISTER_NATIVE_FUNCTION_AS(0x80064610, Online_Construct, "Online_Construct_80064610");

// How many players an item block gives items for: everyone in this course, online.
extern "C" void Online_PlayerNumberSet(CpuContext* ctx) {
    if (g.active && g.inCourse) {
        OnlineClient::View view;
        OnlineClient::GetView(view);
        int n = PlayersInCourse(view);
        int puppets = 0;
        for (int i = 1; i < kMaxPlayers; ++i) puppets += g.puppets[i].actor != 0 ? 1 : 0;
        if (n - 1 > puppets) n = puppets + 1;   // the block asks each of them (daPyMng_c::getPlayer)
        // Four at most, however many play: the block's list of its items, the tables of what each is made with, the
        // players it asks and the game's list of Yoshis all have room for four. For eight it read and wrote past
        // them: items with made-up settings, Yoshis nobody kept, others' memory written over (6 of 8 games crashed).
        n = std::min(n, 4);
        if (n > 1) {
            ctx->gpr[3] = static_cast<uint32_t>(n - 1);
            ODBG("online: item block for %d players\n", n);
            return;
        }
    }
    func_80022390(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80022390, Online_PlayerNumberSet, "Online_PlayerNumberSet_80022390");

// Lives: logged (who gets them, from where).
// ---- Yoshi eating players, players carrying players ----
// What the local game does to a puppet (Yoshi's tongue, being picked up) is done in that player's
// game, to its own player: told with a player act. What that game then does with its player (in a
// Yoshi's mouth, carried) comes back with its position.
void SendPlayerAct(int puppet, uint32_t what, uint32_t c, uint32_t d) {
    const int server = ServerSlotOfPuppet(puppet);
    if (server < 0) return;
    Event e;
    e.type = kEvPlayerAct;
    e.course = g.course;
    e.a = static_cast<uint32_t>(server);
    e.b = what;
    e.c = c;
    e.d = d;
    OnlineClient::SendEvent(e);
    OLOG("online: player act %u to player %d (%08X %08X)\n", what, server + 1, c, d);
}

int PlayerLives() {   // daPyMng_c::mRest of our character
    const uint32_t type = Memory::Read32(kPlayerType);
    return type < 4 ? static_cast<int>(Memory::Read32(kPlayerRest + 4 * type)) : 0;
}

// Addresses the removed bubble feature had hooks on. The generated code is built to call these by name (its
// dispatch profile lists them: without them the game stops at start), so they stay, and only pass on to the game.
extern "C" void func_80064740(CpuContext* ctx);
extern "C" void Online_SearchNearPlayer(CpuContext* ctx) { func_80064740(ctx); }
REGISTER_NATIVE_FUNCTION_AS(0x80064740, Online_SearchNearPlayer, "Online_SearchNearPlayer_80064740");
extern "C" void func_800B0A20(CpuContext* ctx);
extern "C" void Online_StartFadeIn(CpuContext* ctx) { func_800B0A20(ctx); }
REGISTER_NATIVE_FUNCTION_AS(0x800B0A20, Online_StartFadeIn, "Online_StartFadeIn_800b0a20");
extern "C" void func_800607D0(CpuContext* ctx);
extern "C" void Online_StartMissBgm(CpuContext* ctx) { func_800607D0(ctx); }
REGISTER_NATIVE_FUNCTION_AS(0x800607D0, Online_StartMissBgm, "Online_StartMissBgm_800607d0");
extern "C" void func_80138E60(CpuContext* ctx);
extern "C" void Online_BalloonInDamage(CpuContext* ctx) { func_80138E60(ctx); }
REGISTER_NATIVE_FUNCTION_AS(0x80138E60, Online_BalloonInDamage, "Online_BalloonInDamage_80138e60");
extern "C" void func_80138DD0(CpuContext* ctx);
extern "C" void Online_BalloonInNextGoto(CpuContext* ctx) { func_80138DD0(ctx); }
REGISTER_NATIVE_FUNCTION_AS(0x80138DD0, Online_BalloonInNextGoto, "Online_BalloonInNextGoto_80138dd0");
extern "C" void func_80138790(CpuContext* ctx);
extern "C" void Online_BalloonInit(CpuContext* ctx) { func_80138790(ctx); }
REGISTER_NATIVE_FUNCTION_AS(0x80138790, Online_BalloonInit, "Online_BalloonInit_80138790");
extern "C" void func_80138990(CpuContext* ctx);
extern "C" void Online_BalloonEnd(CpuContext* ctx) { func_80138990(ctx); }
REGISTER_NATIVE_FUNCTION_AS(0x80138990, Online_BalloonEnd, "Online_BalloonEnd_80138990");

// dBgGm_c::execute: the course camera.
extern "C" void func_80154F60(CpuContext* ctx);
extern "C" void Online_BgGmExecute(CpuContext* ctx) {
    const uint32_t self = ctx->gpr[3];
    // The game's execute-stop byte (as Online_ActorPreExecute): it also holds the P switch's timer
    // (dPSwManager_c, run from here) and the course's animated tiles. Online the course goes on (a player
    // dying, or in a pipe, while the others play): so do they, but for a boss's stop.
    const uint32_t stopAt = ctx->gpr[13] - 22918;
    const uint8_t stop = g.active && g.inCourse && !g.coop ? Memory::Read8(stopAt) : 0;
    const bool clear = stop != 0 && g.courseFrames - g.bossFrame >= 600u;
    if (clear) Memory::Write8(stopAt, 0);
    func_80154F60(ctx);
    if (clear) Memory::Write8(stopAt, stop);
}
REGISTER_NATIVE_FUNCTION_AS(0x80154F60, Online_BgGmExecute, "Online_BgGmExecute_80154f60");

// daPyMng_c::setHipAttackQuake(type, player): a player's ground pound lands. Its timer (5 frames) goes on,
// and if another player's is on too (two or more landing together), the game shakes the whole screen and
// the enemies on it are hit: couch co-op's POW. Online: the others' landings come as events; ours and
// theirs close together (theirs come in late by the trip) make it, if they landed near each other.
constexpr uint32_t kHipQuakeTimers = 0x80354EB0u;   // s32[4] by player number
constexpr double kHipTogetherMs = 120.0;            // 5 frames, and the trip
constexpr float kHipTogetherX = 32 * 16.0f;         // how far apart the two may land, across: 32 tiles (16 units each)
constexpr float kHipTogetherY = 32 * 16.0f;         // and up or down
extern "C" void func_80060C10(CpuContext* ctx);
namespace {
// The game draws each landing's burst where that player is (0x80060DB0). The other player's stand-in is shown a
// little late, still coming down as the word of its landing gets here: its burst was about a tile up in the air.
// So, for the call, it stands where its player said it landed, and the timer set is its own player number's.
struct HipLanded {
    uint32_t actor = 0;
    float x = 0.0f, y = 0.0f;
};
int HipStandIn(int slot, float x, float y, uint8_t ourNo, HipLanded& put) {
    const int puppet = PuppetOfSlot(slot);
    if (puppet < 1 || puppet >= kMaxPlayers || !g.puppets[puppet].shown || !InRam(g.puppets[puppet].actor)) return -1;
    const int n = PuppetNumber(puppet);
    if (n < 0 || n >= 4 || n == ourNo) return -1;
    put.actor = g.puppets[puppet].actor;
    put.x = RdF(put.actor + kActPos);
    put.y = RdF(put.actor + kActPos + 4);
    Memory::WriteFloat32(put.actor + kActPos, x);
    Memory::WriteFloat32(put.actor + kActPos + 4, y);
    return n;
}
void HipBack(const HipLanded& put) {
    if (put.actor == 0) return;
    Memory::WriteFloat32(put.actor + kActPos, put.x);
    Memory::WriteFloat32(put.actor + kActPos + 4, put.y);
}
void HipQuake(uint32_t type, uint8_t ourNo, int slot, float x, float y) {
    // The other player's timer on, then ours lands: the game counts them.
    HipLanded put;
    int n = HipStandIn(slot, x, y, ourNo, put);
    if (n < 0) n = ourNo == 0 ? 1 : 0;   // (no stand-in of theirs here: any other number, for the count)
    Memory::Write32(kHipQuakeTimers + 4 * static_cast<uint32_t>(n), 5);
    GuestCall quake;
    quake.c->gpr[3] = type;
    quake.c->gpr[4] = ourNo;
    const bool was = g.applyingRemote;
    g.applyingRemote = true;   // (not our landing again: Online_HipAttackQuake)
    quake.Run(0x80060C10u);
    g.applyingRemote = was;
    HipBack(put);
}
// Both games compare the same two landing places, so they always answer alike.
bool HipNear(float ax, float ay, float bx, float by) {
    return std::fabs(ax - bx) <= kHipTogetherX && std::fabs(ay - by) <= kHipTogetherY;
}
void ApplyHipQuake(const Event& e) {
    if (!g.active || !g.inCourse || e.course != g.course || (e.a >> 24) != g.area || e.slot >= kMaxPlayers) return;
    if (!InRam(g.localPlayer)) return;
    const double now = OnlineClient::NowMs();
    float x, y;
    std::memcpy(&x, &e.d, 4);
    std::memcpy(&y, &e.e, 4);
    if (g.hipLandMs > 0 && now - g.hipLandMs < kHipTogetherMs * 2) {   // ours landed just before: together, if near
        if (!HipNear(x, y, g.hipLandX, g.hipLandY)) return;   // (ours still waits: another's, nearer, may come)
        g.hipLandMs = 0;
        OLOG("online: ground pounds together with player %d: the screen shakes (couch co-op's POW)\n", e.slot + 1);
        HipQuake(g.hipLandType, Memory::Read8(g.localPlayer + kPyNumber), e.slot, x, y);
        return;
    }
    g.remoteHipMs[e.slot] = now;
    g.remoteHipX[e.slot] = x;
    g.remoteHipY[e.slot] = y;
}
}  // namespace
extern "C" void Online_HipAttackQuake(CpuContext* ctx) {
    const uint32_t type = ctx->gpr[3];
    const int8_t no = static_cast<int8_t>(ctx->gpr[4]);
    const bool ours = g.active && g.inCourse && !g.coop && !g.applyingRemote && g.localSlot >= 0 && InRam(g.localPlayer) && no >= 0 &&
                      no == static_cast<int8_t>(Memory::Read8(g.localPlayer + kPyNumber)) && type != 2;
    if (!ours) { func_80060C10(ctx); return; }
    const double now = OnlineClient::NowMs();
    const float x = RdF(g.localPlayer + kActPos), y = RdF(g.localPlayer + kActPos + 4);
    int together = 0;
    HipLanded put[kMaxPlayers];
    int numbers[kMaxPlayers];
    for (int i = 0; i < kMaxPlayers; ++i) {
        numbers[i] = -2;   // (not landed with us)
        if (g.remoteHipMs[i] > 0 && now - g.remoteHipMs[i] < kHipTogetherMs && HipNear(x, y, g.remoteHipX[i], g.remoteHipY[i])) {
            ++together;
            numbers[i] = HipStandIn(i, g.remoteHipX[i], g.remoteHipY[i], static_cast<uint8_t>(no), put[i]);
        }
        g.remoteHipMs[i] = 0;
    }
    Event e;
    e.type = kEvShot;   // live only (the server passes it on as one)
    e.course = g.course;
    e.a = static_cast<uint32_t>(g.area) << 24;
    e.b = kHipQuakeTag | (type & 0xFF);
    std::memcpy(&e.d, &x, 4);
    std::memcpy(&e.e, &y, 4);
    OnlineClient::SendEvent(e);
    if (together > 0) {
        g.hipLandMs = 0;
        OLOG("online: ground pounds together (%d other): the screen shakes (couch co-op's POW)\n", together);
        // Their stand-ins' own numbers; one with no stand-in here: any other free number, for the count.
        bool taken[4] = {};
        taken[no & 3] = true;
        for (int i = 0; i < kMaxPlayers; ++i) {
            if (numbers[i] >= 0) { taken[numbers[i]] = true; Memory::Write32(kHipQuakeTimers + 4 * static_cast<uint32_t>(numbers[i]), 5); }
        }
        for (int i = 0; i < kMaxPlayers; ++i) {
            if (numbers[i] != -1) continue;
            for (uint32_t n = 0; n < 4; ++n) {
                if (taken[n]) continue;
                taken[n] = true;
                Memory::Write32(kHipQuakeTimers + 4 * n, 5);
                break;
            }
        }
    } else {
        g.hipLandMs = now;
        g.hipLandType = type;
        g.hipLandX = x;
        g.hipLandY = y;
    }
    func_80060C10(ctx);
    for (int i = 0; i < kMaxPlayers; ++i) HipBack(put[i]);
}
REGISTER_NATIVE_FUNCTION_AS(0x80060C10, Online_HipAttackQuake, "Online_HipAttackQuake_80060c10");

extern "C" void func_8013D7E0(CpuContext* ctx);
extern "C" void Online_PlayerDown(CpuContext* ctx) {
    const uint32_t player = ctx->gpr[3];
    if (g.active && g.inCourse && player == g.localPlayer && InRam(player)) {   // what of, for the log
        if (g.traceProfile >= 3) {   // testing: who asked for it (the guest's stack)
            char chain[200] = "";
            size_t at = 0;
            uint32_t sp = ctx->gpr[1];
            for (int i = 0; i < 12 && InMem(sp) && at + 10 < sizeof(chain); ++i) {
                const uint32_t prev = Memory::Read32(sp);
                if (!InMem(prev)) break;
                at += static_cast<size_t>(std::snprintf(chain + at, sizeof(chain) - at, " %08X", Memory::Read32(prev + 4)));
                sp = prev;
            }
            OLOG("online: test: down asked from%s\n", chain);
        }
        const uint32_t bg = Memory::Read32(kBgParameter), car = CarOf(0);
        OLOG("online: down (%08X) at %.0f,%.0f speed %.1f,%.1f, frame %u (run ahead %u, now %d), screen %.0f,%.0f, demo %08X, unhurt %u, state %s, car %.0f,%.0f rider %d, joining %d\n",
             ctx->lr, RdF(player + kActPos), RdF(player + kActPos + 4), RdF(player + kActSpeed), RdF(player + kActSpeed + 4), g.courseFrames, g.aheadFrames,
             g.aheadRun ? 1 : 0, InRam(bg) ? RdF(bg + 0x38) : 0.0f, InRam(bg) ? RdF(bg + 0x3C) : 0.0f, Memory::Read32(kPlayersInDemo), Memory::Read32(player + kPyNoDamage),
             StateName(Memory::Read32(player + kPyStateNow)).c_str(), car != 0 ? RdF(car + kActPos) : 0.0f, car != 0 ? RdF(car + kActPos + 4) : 0.0f,
             car == 0 ? -1 : Memory::Read32(car + kCarRider) == player ? 1 : 0, g.join.car ? (g.join.following ? 2 : 1) : 0);
    }
    if (g.arena > 0 && g.active && g.inCourse && player == g.localPlayer && InRam(player)) {   // testing: no death ends the round of the stops
        if (g.arenaSaved++ < 20) OLOG("online: arena: a death at %.0f,%.0f let be\n", RdF(player + kActPos), RdF(player + kActPos + 4));
        g.arenaBack = true;
        return;
    }
    if (g.active && g.inCourse && !g.coop && g.localSlot >= 0 && player == g.localPlayer && InRam(player) && !g.cleared) {
        OLOG("online: our player dies (lives %d)\n", PlayerLives());
    }
    func_8013D7E0(ctx);
    if (player == g.localPlayer && g.active && g.inCourse && !g.coop) g.localDead = true;   // dying, to the others
}
REGISTER_NATIVE_FUNCTION_AS(0x8013D7E0, Online_PlayerDown, "Online_PlayerDown_8013d7e0");

// Snowman Pokeys (EN_SANBO, Newer's snow ones: size nybble 2 in their settings) take no harm from ice balls:
// Newer's patch on its hitCallback_Ice (0x80A9D940, a branch to 0x80E6A1AC after the prologue) returns 0 for
// them with `mtlr r0; blr` without its epilogue: the 32-byte stack frame the prologue made stays pushed and
// r28 (set to `this`) is not given back, so the dEn_c::normal_collcheck that called it goes on with its
// stack 32 bytes off (the 5-3 title demo crashed the moment Mario's ice ball hit one). The same answer, 0,
// is given here before the prologue runs; every other Pokey goes through the game's own.
extern "C" void func_80A9D940(CpuContext* ctx);
extern "C" void Fix_SanboHitIce(CpuContext* ctx) {
    const uint32_t self = ctx->gpr[3];
    if (InRam(self) && ((Memory::Read32(self + 4) >> 24) & 15) == 2) {
        static int logs = 0;
        if (logs++ < 3) OLOG("fix: a snowman Pokey (%08X) hit by an ice ball: no effect (Newer's answer, without its broken return)\n", self);
        ctx->gpr[3] = 0;
        return;
    }
    func_80A9D940(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80A9D940, Fix_SanboHitIce, "Fix_SanboHitIce_80a9d940");

// Pokey segments (EN_SANBO parts, profile 147): their create (0x80A9F6F0) runs Newer's size patch (leaf
// 0x80DFA240): with the settings' size nybble 2 it scales the four floats at this+328 by the size's factor,
// but this+328 is the segment's dCc_c (its vtable 0x80310DF0, owner, ...), not its collision data. Read as
// a float the vtable is a denormal, and scaled it is another (0x807271AB...), which crashed the 5-3 demo.
// The vtable word is put back.
extern "C" void func_80A9F6F0(CpuContext* ctx);
extern "C" void Fix_SanboPartsCreate(CpuContext* ctx) {
    const uint32_t self = ctx->gpr[3];
    uint32_t saved[4] = {};
    const bool ok = InRam(self);
    if (ok) for (int i = 0; i < 4; ++i) saved[i] = Memory::Read32(self + 328 + 4 * i);
    func_80A9F6F0(ctx);
    if (!ok) return;
    const uint32_t ret = ctx->gpr[3];
    if (Memory::Read32(self + 328) != saved[0]) {
        static int logs = 0;
        if (logs++ < 5) {
            OLOG("fix: Pokey segment %08X: its collision box's vtable scaled by Newer's size patch (%08X -> %08X): put back\n",
                 self, saved[0], Memory::Read32(self + 328));
        }
        Memory::Write32(self + 328, saved[0]);   // (the others: the owner is set after it, the rest stays 0)
    }
    ctx->gpr[3] = ret;
}
REGISTER_NATIVE_FUNCTION_AS(0x80A9F6F0, Fix_SanboPartsCreate, "Fix_SanboPartsCreate_80a9f6f0");

// daIce_c::execute: each ice block, with the enemy frozen in it (its parent), seen running.
extern "C" void func_8011BC30(CpuContext* ctx);
extern "C" void Online_IceExecute(CpuContext* ctx) {
    const uint32_t ice = ctx->gpr[3];
    if (g.active && g.inCourse && InRam(ice)) {
        const uint32_t parent = IceParent(ice);
        if (parent != 0) g.iceByParent[Memory::Read32(parent)] = {ice, g.seq};
    }
    func_8011BC30(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x8011BC30, Online_IceExecute, "Online_IceExecute_8011bc30");

// daIce_c::setCarry(carrier): an ice block picked up. By our player: ours (HeldByUs) while it stays in
// the state this puts it in.
extern "C" void func_8011ED10(CpuContext* ctx);
extern "C" void Online_IceSetCarry(CpuContext* ctx) {
    const uint32_t ice = ctx->gpr[3], carrier = ctx->gpr[4];
    func_8011ED10(ctx);
    if (g.active && g.inCourse && InRam(ice) && carrier == g.localPlayer && InRam(carrier)) {
        g.ourIce = ice;
        g.ourIceState = EnemyState(ice);
        const uint32_t parent = IceParent(ice);
        OLOG("online: our player picks up an ice block (%08X, state %s, enemy %08X profile %d)\n", ice,
             StateName(g.ourIceState).c_str(), parent, parent ? static_cast<int>(Profile(parent)) : -1);
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x8011ED10, Online_IceSetCarry, "Online_IceSetCarry_8011ed10");

// In another player's Yoshi's mouth, wanting out: its rider's game lets go (and says so: spat out).
void AskLetOut(const char* why) {
    if (g.eatenBy == 0) return;
    if (g.letOutFirst == 0) g.letOutFirst = std::max(1u, g.courseFrames);
    if (g.letOutAt != 0 && g.courseFrames - g.letOutAt < 15) return;   // (asked just now)
    g.letOutAt = std::max(1u, g.courseFrames);
    const int puppet = PuppetOfSlot(g.eatenBySlot);
    OLOG("online: in player %d's Yoshi: asking to be let out (%s)\n", g.eatenBySlot + 1, why);
    if (puppet > 0) SendPlayerAct(puppet, kActLetOut, static_cast<uint32_t>(g.eatenBy >> 32), static_cast<uint32_t>(g.eatenBy));
}

// The player in a Yoshi's mouth struggles (the jump, in dAcPy_c::executeState_PlayerEat): the game has that
// Yoshi spit it out. On the copy here of another player's Yoshi that freed our player in this game only:
// the rider's kept it in the mouth (unseen, its name over the Yoshi) for as long as they did not spit.
extern "C" void Online_YoshiStruggle(CpuContext* ctx) {
    if (g.active && g.inCourse && !g.coop && !g.applyingRemote && ctx->gpr[4] == g.localPlayer && g.eatenBy != 0) {
        AskLetOut("struggling");
        ctx->gpr[3] = 1;   // (it will: the player then leaps out rather than rolls)
        return;
    }
    func_8014EEF0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x8014EEF0, Online_YoshiStruggle, "Online_YoshiStruggle_8014eef0");

// The local player's Yoshi doing something to a puppet: that player's game hears of it.
void EatHook(CpuContext* ctx, uint32_t what, void (*original)(CpuContext*)) {
    if (g.active && g.inCourse && !g.coop && !g.applyingRemote && ctx->gpr[3] == g.localPlayer && InRam(g.localPlayer) &&
        g.yoshiKeys.count(ctx->gpr[4]) != 0) {
        if (g.eatenBy != 0 && g.yoshiKeys[ctx->gpr[4]] == g.eatenBy) {
            // In that Yoshi's mouth, and its copy here lets go by itself: not before its rider's game does,
            // or we are free here and still in its mouth there. Asked there; held on to here (EatenMove).
            if (what == kActEatSpitOut || what == kActEatTongueOff) AskLetOut("its copy here lets go");
            return;
        }
        // Our player taken by another player's Yoshi here (its copy's tongue, run by this game): only the
        // rider's game eats (and tells us, ApplyPlayerAct); its copy here has nothing on its tongue.
        if (g.eatBlockLogs < 10) {
            ++g.eatBlockLogs;
            OLOG("online: another player's Yoshi (copy here) grabs us (%u): no, its rider's game decides\n", what);
        }
        if (Memory::Read32(ctx->gpr[4] + kYoshiEating) == Memory::Read32(g.localPlayer)) Memory::Write32(ctx->gpr[4] + kYoshiEating, 0);
        Memory::Write32(g.localPlayer + kActEatenBy, 0);
        Memory::Write8(g.localPlayer + kActEatStage, 0);
        return;
    }
    const int puppet = PuppetIndex(ctx->gpr[3]);
    uint64_t spat = 0;
    if (puppet >= 0 && !g.applyingRemote) {
        auto it = g.yoshiKeys.find(ctx->gpr[4]);
        // (Letting go counts from any Yoshi that has them by us: knocked off it, we ride it no more.)
        if (it != g.yoshiKeys.end() && (ctx->gpr[4] == RideYoshi(g.localPlayer) ||
                                        ((what == kActEatSpitOut || what == kActEatTongueOff) && puppet > 0 && g.weAte[puppet] == it->second))) {
            if (puppet > 0) {
                g.weAte[puppet] = what == kActEatTongue || what == kActEatMouth ? it->second : 0;
                g.weAteLost[puppet] = 0;
            }
            if (what == kActEatSpitOut && puppet > 0) spat = it->second;   // told below, with where from
            else SendPlayerAct(puppet, what, static_cast<uint32_t>(it->second >> 32), static_cast<uint32_t>(it->second));
        }
    }
    if (g_debug && puppet > 0 && what == kActEatSpitOut && !g.eatSnap.empty()) {
        g.eatDiffPuppet = puppet;
        g.eatDiffAt = g.courseFrames + 60;
    }
    const uint32_t standIn = ctx->gpr[3], eater = ctx->gpr[4];
    original(ctx);
    if (spat != 0) {
        // Where the game spits one out goes by the Yoshi's mouth as it is posed right then (spitting: low and near;
        // its rider getting off: 9 px higher, and they land 10 px further). Only this game has that pose: told
        // with it, as the place from the Yoshi, or their own game spat them from where its copy's mouth happened to be.
        const float dx = RdF(standIn + kActPos) - RdF(eater + kActPos), dy = RdF(standIn + kActPos + 4) - RdF(eater + kActPos + 4);
        const int server = ServerSlotOfPuppet(puppet);
        if (server >= 0) {
            Event e;
            e.type = kEvPlayerAct;
            e.course = g.course;
            e.a = static_cast<uint32_t>(server);
            e.b = what;
            e.c = static_cast<uint32_t>(spat >> 32);
            e.d = static_cast<uint32_t>(spat);
            e.e = 1;
            std::memcpy(&e.f, &dx, 4);
            std::memcpy(&e.g, &dy, 4);
            OnlineClient::SendEvent(e);
            OLOG("online: player act %u to player %d (%08X %08X), spat from %.1f,%.1f of the Yoshi\n", what, server + 1, e.c, e.d, dx, dy);
        }
    }
    // Let go of (spat out, off the tongue): the stand-in back to waiting, or it could never be landed on again.
    if (puppet > 0 && (what == kActEatSpitOut || what == kActEatTongueOff)) g.resetPuppets |= 1u << puppet;
}
extern "C" void Online_EatTongue(CpuContext* ctx) { EatHook(ctx, kActEatTongue, func_8013AC50); }
extern "C" void Online_EatTongueOff(CpuContext* ctx) { EatHook(ctx, kActEatTongueOff, func_8013AC70); }
extern "C" void Online_EatMouth(CpuContext* ctx) { EatHook(ctx, kActEatMouth, func_8013AC90); }
extern "C" void Online_EatSpitOut(CpuContext* ctx) { EatHook(ctx, kActEatSpitOut, func_8013AD30); }
REGISTER_NATIVE_FUNCTION_AS(0x8013AC50, Online_EatTongue, "Online_EatTongue_8013ac50");

// daYoshi_c::setHitTongueActor: a Yoshi's tongue catches something. The copy here of a Yoshi another
// player rides catches nothing (its tongue plays as there): what it eats is its rider's game's, and
// comes from there (a player: ApplyPlayerAct; an enemy: its kill). Caught here too, our own player was
// pulled into it while its game never ate us.
extern "C" void func_8014ED90(CpuContext* ctx);
extern "C" void Online_YoshiHitTongue(CpuContext* ctx) {
    if (g.active && g.inCourse && !g.coop && !g.applyingRemote) {
        auto yk = g.yoshiKeys.find(ctx->gpr[3]);
        if (yk != g.yoshiKeys.end() && ctx->gpr[3] != RideYoshi(g.localPlayer) && RiddenElsewhere(yk->second)) {
            if (g.eatBlockLogs < 20) {
                ++g.eatBlockLogs;
                OLOG("online: player %d's Yoshi (copy here) catches profile %u: not here, its rider's game eats\n",
                     g.yoshiRemoteSlot[yk->second] + 1, Profile(ctx->gpr[4]));
            }
            return;
        }
    }
    func_8014ED90(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x8014ED90, Online_YoshiHitTongue, "Online_YoshiHitTongue_8014ed90");
REGISTER_NATIVE_FUNCTION_AS(0x8013AC70, Online_EatTongueOff, "Online_EatTongueOff_8013ac70");
REGISTER_NATIVE_FUNCTION_AS(0x8013AC90, Online_EatMouth, "Online_EatMouth_8013ac90");
REGISTER_NATIVE_FUNCTION_AS(0x8013AD30, Online_EatSpitOut, "Online_EatSpitOut_8013ad30");

// Held up by another player's stand-in, ours is put at its hands, and as its pick-up starts those are down
// by its feet, a little inside the floor. Let go of there (shaking free at once, as two players who keep
// picking each other up do), ours started in the floor and came out a tile lower, through the ground.
// Never lower than the feet of the one holding it.
void NotBelowHolder(int holder, const char* when) {
    const uint32_t by = holder >= 1 && holder < kMaxPlayers ? g.puppets[holder].actor : 0;
    if (!InRam(by) || !InRam(g.localPlayer)) return;
    const float feet = RdF(by + kActPos + 4), ours = RdF(g.localPlayer + kActPos + 4);
    if (!(ours < feet) || feet - ours > 64.0f) return;
    Memory::WriteFloat32(g.localPlayer + kActPos + 4, feet);
    if (when != nullptr) OLOG("online: held by player %d, %.1f under their feet %s: up to them\n", ServerSlotOfPuppet(holder) + 1, feet - ours, when);
}

// States the local game sets on a puppet: carried (and the rest of it) go to that player's game.
bool ForwardedPlayerState(const std::string& name) {
    for (const char* yes : {"Carry", "Throw", "Hang"}) {
        if (name.find(yes) != std::string::npos) return true;
    }
    return false;
}
extern "C" void Online_PlChangeState(CpuContext* ctx) {
    const int puppet = g.active && g.inCourse ? PuppetIndex(ctx->gpr[3]) : -1;
    if (g.active && g.inCourse && g.plStates.size() < 400 && InRam(ctx->gpr[4])) g.plStates.emplace(StateName(ctx->gpr[4]), ctx->gpr[4]);
    if (g.traceProfile == 3 && g.active && g.inCourse && ctx->gpr[3] == g.localPlayer) {
        OLOG("online: we go to state %s (param %08X)\n", StateName(ctx->gpr[4]).c_str(), ctx->gpr[5]);
    } else if (g.traceProfile == 3 && g.coop && g.inCourse && ctx->gpr[3] == GetPlayer(1)) {
        OLOG("online: player 2 goes to state %s (param %08X) at seq %u\n", StateName(ctx->gpr[4]).c_str(), ctx->gpr[5], g.seq);
    }
    if (g.active && g.inCourse && ctx->gpr[3] == g.localPlayer && g.carriedBy != 0 && !g.applyingRemote &&
        StateName(ctx->gpr[4]) != "dAcPy_c::StateID_CarryPlayer") {
        // Held, and out of it by ourselves (a spin jump shakes free, hurt...): the one holding us lets go too.
        const int holder = g.carriedBy;
        OLOG("online: free of player %d's hold by ourselves (%s)\n", ServerSlotOfPuppet(holder) + 1, StateName(ctx->gpr[4]).c_str());
        NotBelowHolder(holder, "as we get free");
        g.carriedBy = 0;
        Memory::Write32(g.localPlayer + kPyCarriedBy, 0);
        if (InRam(g.puppets[holder].actor)) Memory::Write32(g.puppets[holder].actor + kPyCarrying, 0);
        SendPlayerAct(holder, kActFree, 0, 0);
    }
    if (puppet >= 0 && !g.applyingRemote) {
        const std::string name = StateName(ctx->gpr[4]);
        if (g.plStateLogs++ < 200) {
            OLOG("online: puppet %d to state %s (param %08X, from %08X)\n", puppet, name.c_str(), ctx->gpr[5], ctx->lr);
        }
        if (name == "dAcPy_c::StateID_CarryPlayer" && g.carriedBy == puppet) {
            // They hold us (their lift won over ours): not held by us as well.
            OLOG("online: puppet %d holds us: not lifted by us too\n", puppet);
            return;
        }
        if (name == "dAcPy_c::StateID_CarryPlayer") {   // we lift them: their game lifts them by our stand-in
            g.carriedPuppet = puppet;
            SendPlayerAct(puppet, kActLift, 0, 0);
        } else if (puppet == g.carriedPuppet) {   // let go of (thrown, dropped): told with its speed next frame
            g.carriedPuppet = 0;
            g.releasedPuppet = puppet;
            g.releasedState = ctx->gpr[4];
        } else if (ForwardedPlayerState(name)) {
            SendPlayerAct(puppet, kActState, ctx->gpr[4], ctx->gpr[5] == g.localPlayer ? 1u : 0u);
        } else if (name == "dAcPy_c::StateID_RollSlip") {
            // Spat out by our Yoshi, it would roll here and stay in that roll for good (a stand-in runs no
            // state of its own), where nobody can land on it or lift it: its own game rolls it; here it is
            // back to waiting, as made.
            // (Not reset in here: the game is changing its state, and a change made inside that is lost.)
            OLOG("online: puppet %d spat out: idle here (its game does the roll)\n", puppet);
            func_80047390(ctx);
            g.resetPuppets |= 1u << puppet;
            return;
        }
    }
    func_80047390(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80047390, Online_PlChangeState, "Online_PlChangeState_80047390");

// A stand-in out of the state a lift, throw or Yoshi left it in: it runs none of its own, so nothing
// would ever end it (the thrower it ignores, its status, the state itself): as it was made again.
void ResetPuppetState(int puppet) {
    const uint32_t a = puppet >= 1 && puppet < kMaxPlayers ? g.puppets[puppet].actor : 0;
    if (!InRam(a)) return;
    const Puppet& pp = g.puppets[puppet];
    Memory::Write32(a + kActThrownBy, 0);
    Memory::Write32(a + kActThrownBy + 4, 0);
    Memory::Write32(a + kPyCarriedBy, 0);
    if (!InRam(pp.idleState)) return;
    if (Memory::Read32(a + kPyStateNow) != pp.idleState) {
        GuestCall call;
        call.c->gpr[3] = a;
        call.c->gpr[4] = pp.idleState;
        call.c->gpr[5] = 0;
        g.applyingRemote = true;
        call.Run(kFnPlChangeState);
        g.applyingRemote = false;
    }
    for (int i = 0; i < 6; ++i) Memory::Write32(a + kPyStatus + 4 * i, pp.idleStatus[i]);
    // What a Yoshi's tongue and mouth leave set and the player's own execute (puppets skip it) would
    // clear: its body's and feet's collision marks (dCc_c +0x98 bit 17, +0x9C bit 31, +0xA1), and the
    // eaten counters (+0xEB4, +0x14A4, +0x156C, +0x27EC, +0x27F4). Left set, nobody lands on it or lifts it.
    for (uint32_t cc : {kPyBodyCc, 4452u}) {
        Memory::Write32(a + cc + 0x98, Memory::Read32(a + cc + 0x98) & ~0x00020000u);
        Memory::Write32(a + cc + 0x9C, Memory::Read32(a + cc + 0x9C) & ~0x80000000u);
        Memory::Write8(a + cc + 0xA1, 0);
    }
    for (uint32_t off : {0xEB4u, 0x14A4u, 0x156Cu, 0x27ECu, 0x27F4u}) Memory::Write32(a + off, 0);
    OLOG("online: puppet %d idle again (%s)\n", puppet, StateName(Memory::Read32(a + kPyStateNow)).c_str());
}

bool InPlayerEat() {
    return InRam(g.localPlayer) && StateName(Memory::Read32(g.localPlayer + kPyStateNow)) == "dAcPy_c::StateID_PlayerEat";
}

// A player our Yoshi has in its mouth wants out (struggling, or not in it in their game at all).
void LetOut(int puppet, uint64_t key) {
    if (puppet < 1 || puppet >= kMaxPlayers) return;
    const uint32_t a = g.puppets[puppet].actor;
    auto it = g.yoshis.find(key);
    const uint32_t yoshi = it != g.yoshis.end() ? it->second : 0;
    if (!InRam(a) || !InRam(yoshi) || Memory::Read32(yoshi + kYoshiEating) != Memory::Read32(a)) {
        OLOG("online: player %d wants out of our Yoshi: it does not have them\n", ServerSlotOfPuppet(puppet) + 1);
        g.weAte[puppet] = 0;
        SendPlayerAct(puppet, kActEatSpitOut, static_cast<uint32_t>(key >> 32), static_cast<uint32_t>(key));
        return;
    }
    g.weAte[puppet] = key;   // (its spit is told, whoever rides it)
    GuestCall call;   // as the game does for a player on this Wii: spits it out (told by Online_EatSpitOut)
    call.c->gpr[3] = yoshi;
    call.c->gpr[4] = a;
    call.Run(kFnYoshiStruggle);
    bool lets = call.c->gpr[3] != 0;
    if (!lets) {   // (the Yoshi is not eating by its state: out all the same)
        call.c->gpr[3] = yoshi;
        call.c->gpr[4] = 1;
        call.Run(kFnYoshiSpitOut);
        lets = call.c->gpr[3] != 0;
    }
    OLOG("online: player %d struggles out of our Yoshi (%d)\n", ServerSlotOfPuppet(puppet) + 1, lets ? 1 : 0);
}

// Our Yoshi's mouth against what the others' games were told: gone from it with no spit seen (the Yoshi
// lost, hurt, taken into another area), their player would stay eaten in its own game.
void CheckWeAte() {
    for (int i = 1; i < kMaxPlayers; ++i) {
        if (g.weAte[i] == 0) continue;
        const uint32_t a = g.puppets[i].actor;
        auto it = g.yoshis.find(g.weAte[i]);
        const uint32_t yoshi = it != g.yoshis.end() ? it->second : 0;
        if (InRam(a) && InRam(yoshi) && Memory::Read32(yoshi + kYoshiEating) == Memory::Read32(a)) { g.weAteLost[i] = 0; continue; }
        if (++g.weAteLost[i] < 5) continue;
        OLOG("online: our Yoshi does not have player %d any more: told\n", ServerSlotOfPuppet(i) + 1);
        const uint64_t key = g.weAte[i];
        g.weAte[i] = 0;
        g.weAteLost[i] = 0;
        SendPlayerAct(i, kActEatSpitOut, static_cast<uint32_t>(key >> 32), static_cast<uint32_t>(key));
        g.resetPuppets |= 1u << i;
    }
}

void ApplyPlayerAct(const Event& e) {
    if (!g.inCourse || e.course != g.course || static_cast<int>(e.a) != g.localSlot || !InRam(g.localPlayer)) return;
    if (e.b == kActCarBump) {
        float x, y;
        std::memcpy(&x, &e.c, 4);
        std::memcpy(&y, &e.d, 4);
        CarBumped(PuppetOfSlot(e.slot), x, y);
        return;
    }
    if (e.b == kActLetOut) {
        LetOut(PuppetOfSlot(e.slot), (static_cast<uint64_t>(e.c) << 32) | e.d);
        return;
    }
    const int puppet = PuppetOfSlot(e.slot);
    const uint32_t by = puppet >= 1 && puppet < kMaxPlayers ? g.puppets[puppet].actor : 0;
    // Lifting them already: from the start of our lift the game has them as ours to carry (+10872), a
    // few frames before their stand-in is in its carried state (g.carriedPuppet). Held by each other, the
    // two games' players would each hold the other (the game does not survive that).
    const bool weLiftThem = InRam(by) && (g.carriedPuppet == puppet ||
                            (Memory::Read32(g.localPlayer + kPyCarrying) != 0 &&
                             Memory::Read32(g.localPlayer + kPyCarrying) == Memory::Read32(by)));
    GuestCall call;
    call.c->gpr[3] = g.localPlayer;
    g.applyingRemote = true;
    if (e.b >= kActEatTongue && e.b <= kActEatSpitOut) {
        const uint64_t key = (static_cast<uint64_t>(e.c) << 32) | e.d;
        auto it = g.yoshis.find(key);
        const uint32_t yoshi = it != g.yoshis.end() ? it->second : 0;
        OLOG("online: player %d's Yoshi %s us (Yoshi here %08X)\n", e.slot + 1,
             e.b == kActEatTongue ? "licks" : e.b == kActEatTongueOff ? "lets go of" : e.b == kActEatMouth ? "swallows" : "spits out", yoshi);
        const bool takes = e.b == kActEatTongue || e.b == kActEatMouth;
        const char* cannot = !takes ? nullptr : !InRam(yoshi) ? "no such Yoshi here"
                             : RideYoshi(g.localPlayer) != 0 ? "we ride one"
                             : e.b == kActEatMouth && !InPlayerEat() && g.eatenBy != key ? "not on its tongue" : nullptr;
        if (cannot != nullptr) {
            // Got on a Yoshi, hurt, gone... in the moment their tongue took to get here: put in a mouth then,
            // the player is in two states at once. Not eaten: their Yoshi lets go of our stand-in.
            OLOG("online: not eaten (%s): their Yoshi lets go\n", cannot);
            g.applyingRemote = false;
            g.eatenBy = 0;
            if (puppet > 0) SendPlayerAct(puppet, kActLetOut, e.c, e.d);
            return;
        }
        if (InRam(yoshi) && (takes || InPlayerEat() || g.eatenBy == key)) {
            // The links Yoshi's own tongue makes (daYoshi_c::setHitTongueActor): the one eaten knows its
            // eater (+872; its PlayerEat state lets go at once without one) and how far in it is (+876:
            // 1 on the tongue, 2 in the mouth), the Yoshi what it has (+5408).
            const bool held = e.b == kActEatTongue || e.b == kActEatMouth;
            Memory::Write32(g.localPlayer + kActEatenBy, held ? Memory::Read32(yoshi) : 0);
            Memory::Write8(g.localPlayer + kActEatStage, held ? (e.b == kActEatMouth ? 2 : 1) : 0);
            Memory::Write32(yoshi + kYoshiEating, held ? Memory::Read32(g.localPlayer) : 0);
            call.c->gpr[3] = g.localPlayer;
            call.c->gpr[4] = yoshi;
            call.Run(e.b == kActEatTongue ? kFnEatTongue : e.b == kActEatTongueOff ? kFnEatTongueOff
                     : e.b == kActEatMouth ? kFnEatMouth : kFnEatSpitOut);
            const float side = Memory::Read8(yoshi + kActDirection) == 0 ? 1.0f : -1.0f;
            if (e.b == kActEatTongue) {   // on the tongue as in couch co-op (the copy's tongue here is not where the rider's is)
                g.eatenDx = 45.0f;
                Memory::WriteFloat32(g.localPlayer + kActPos, RdF(yoshi + kActPos) + side * 45.0f);
                Memory::WriteFloat32(g.localPlayer + kActPos + 4, RdF(yoshi + kActPos + 4) + 17.4f);
            } else if (e.b == kActEatSpitOut) {
                // Spat from where the rider's game spat our stand-in (the mouth of the Yoshi as posed there; the copy
                // here is not in that pose). Without it (an older game): as couch co-op spits, 18.4 in front, 10.6 up.
                float dx = side * 18.4f, dy = 10.6f;
                if (e.e == 1) {
                    float tx, ty;
                    std::memcpy(&tx, &e.f, 4);
                    std::memcpy(&ty, &e.g, 4);
                    if (std::isfinite(tx) && std::isfinite(ty) && std::fabs(tx) < 64.0f && std::fabs(ty) < 64.0f) { dx = tx; dy = ty; }
                }
                Memory::WriteFloat32(g.localPlayer + kActPos, RdF(yoshi + kActPos) + dx);
                Memory::WriteFloat32(g.localPlayer + kActPos + 4, RdF(yoshi + kActPos + 4) + dy);
                OLOG("online: spat out from %.1f,%.1f of the Yoshi\n", dx, dy);
            }
            g.eatenBy = held ? key : 0;
            g.eatenBySlot = e.slot;
            g.eatenStage = e.b == kActEatMouth ? 2 : 1;
            g.eatenAlone = g.eatenNotIn = 0;
            if (!held || e.b == kActEatTongue) g.letOutAt = g.letOutFirst = 0;
        }
    } else if (e.b == kActLift && g.join.Placing()) {
        OLOG("online: player %d lifts us while we are put into the course: not lifted\n", e.slot + 1);
        if (puppet > 0) SendPlayerAct(puppet, kActFree, 0, 0);
    } else if (e.b == kActLift && InRam(by) && weLiftThem && g.localSlot < e.slot) {
        // We lifted each other at once: the lower slot's lift stands (their game drops ours).
        OLOG("online: player %d lifts us while we lift them: ours stands\n", e.slot + 1);
    } else if (e.b == kActLift && InRam(by)) {
        if (weLiftThem) {   // we lifted each other at once: theirs stands, ours is let go
            OLOG("online: player %d lifts us while we lift them: theirs stands\n", e.slot + 1);
            g.carriedPuppet = 0;
            call.c->gpr[3] = g.localPlayer;
            call.c->gpr[4] = by;   // dAcPy_c::cancelCarry(actor): lets go only of the one it holds
            call.Run(kFnReleaseCarry);
            Memory::Write32(g.localPlayer + kPyCarrying, 0);
            Memory::Write32(by + kPyCarriedBy, 0);
            ResetPuppetState(puppet);
            call.c->gpr[3] = g.localPlayer;
        }
        OLOG("online: player %d lifts us\n", e.slot + 1);
        Memory::Write32(g.localPlayer + kPyCarriedBy, 0);
        call.c->gpr[4] = by;
        call.Run(kFnSpinLiftUpActor);
        Memory::Write32(by + kPyCarrying, Memory::Read32(g.localPlayer));   // the stand-in holds us
        g.carriedBy = puppet;
    } else if (e.b == kActFree && InRam(by)) {
        // The one we hold got free by themselves in their game: we let go of their stand-in here.
        if (weLiftThem) {
            OLOG("online: player %d got free of our hold\n", e.slot + 1);
            g.carriedPuppet = 0;
            call.c->gpr[3] = g.localPlayer;
            call.c->gpr[4] = by;   // dAcPy_c::cancelCarry(actor): lets go only of the one it holds
            call.Run(kFnReleaseCarry);
            Memory::Write32(g.localPlayer + kPyCarrying, 0);
            Memory::Write32(by + kPyCarriedBy, 0);
            ResetPuppetState(puppet);
        }
    } else if (e.b == kActRelease) {
        const float sx = static_cast<int16_t>(e.d >> 16) / 64.0f, sy = static_cast<int16_t>(e.d & 0xFFFF) / 64.0f;
        OLOG("online: player %d lets go of us (%s, speed %.2f,%.2f)\n", e.slot + 1, StateName(e.c).c_str(), sx, sy);
        if (g.carriedBy == puppet) NotBelowHolder(puppet, "as they let go");
        Memory::Write32(g.localPlayer + kPyCarriedBy, 0);
        if (InRam(by)) Memory::Write32(by + kPyCarrying, 0);
        g.carriedBy = 0;
        if (InRam(e.c)) {
            call.c->gpr[4] = e.c;
            call.c->gpr[5] = 0;
            call.Run(kFnPlChangeState);
        }
        Memory::WriteFloat32(g.localPlayer + 268, sx);
        if (sy != 0.0f) Memory::WriteFloat32(g.localPlayer + kActSpeed + 4, sy);
    } else if (e.b == kActState && InRam(e.c)) {
        OLOG("online: player %d puts us in state %s\n", e.slot + 1, StateName(e.c).c_str());
        call.c->gpr[4] = e.c;
        call.c->gpr[5] = e.d == 1 ? by : 0;
        call.Run(kFnPlChangeState);
    }
    g.applyingRemote = false;
}

// In another player's Yoshi's mouth: it moves this player along, as that Yoshi does in its game.
void EatenMove() {
    if (g.eatenBy == 0 || !InRam(g.localPlayer)) return;
    auto it = g.yoshis.find(g.eatenBy);
    if (it == g.yoshis.end() || !InRam(it->second)) { g.eatenBy = 0; return; }
    const uint32_t yoshi = it->second;
    if (InPlayerEat()) {
        g.eatenNotIn = 0;
    } else if (++g.eatenNotIn >= 5) {   // out of it by something else here (time up, the goal...): their Yoshi lets go too
        g.letOutAt = 0;
        AskLetOut("out of it here");
        if (Memory::Read32(yoshi + kYoshiEating) == Memory::Read32(g.localPlayer)) Memory::Write32(yoshi + kYoshiEating, 0);
        g.eatenBy = 0;
        g.letOutAt = g.letOutFirst = 0;
        return;
    }
    // The rider gone (left, disconnected), or no answer to our asking: out by ourselves.
    g.eatenAlone = RiddenElsewhere(g.eatenBy) ? 0 : g.eatenAlone + 1;
    const bool unanswered = g.letOutFirst != 0 && g.courseFrames - g.letOutFirst > 120;
    if (g.eatenAlone > 60 || unanswered) {
        OLOG("online: out of player %d's Yoshi by ourselves (%s)\n", g.eatenBySlot + 1, unanswered ? "no answer" : "nobody rides it");
        g.letOutAt = 0;
        AskLetOut("out by ourselves");
        GuestCall out;
        out.c->gpr[3] = g.localPlayer;
        out.c->gpr[4] = yoshi;
        g.applyingRemote = true;
        out.Run(kFnEatSpitOut);
        g.applyingRemote = false;
        Memory::Write32(g.localPlayer + kActEatenBy, 0);
        Memory::Write8(g.localPlayer + kActEatStage, 0);
        Memory::Write32(yoshi + kYoshiEating, 0);
        g.eatenBy = 0;
        g.letOutAt = g.letOutFirst = 0;
        return;
    }
    // The links between the two, kept while its rider's game has us (its copy here may drop them).
    if (g.eatenNotIn != 0) return;
    Memory::Write32(g.localPlayer + kActEatenBy, Memory::Read32(yoshi));
    if (Memory::Read8(g.localPlayer + kActEatStage) == 0) Memory::Write8(g.localPlayer + kActEatStage, static_cast<uint8_t>(g.eatenStage));
    Memory::Write32(yoshi + kYoshiEating, Memory::Read32(g.localPlayer));
    GuestCall call;
    call.c->gpr[3] = g.localPlayer;
    call.c->gpr[4] = it->second;
    g.applyingRemote = true;
    call.Run(kFnEatMove);
    g.applyingRemote = false;
    // Where the game holds one eaten goes by the Yoshi's tongue and mouth, and its copy here caught nothing with
    // its own: our player leapt a tile away as it was licked and sat 20 px out in front of the mouth. As measured
    // in couch co-op, frame by frame: on the tongue 45 px in front of the Yoshi and 17.4 up; swallowed, drawn in
    // over three frames to 25.6 px in front and 18.5 up, and there whatever the Yoshi does.
    const float side = Memory::Read8(yoshi + kActDirection) == 0 ? 1.0f : -1.0f;
    const bool in = Memory::Read8(g.localPlayer + kActEatStage) == 2;
    g.eatenDx = in ? std::max(25.6f, g.eatenDx - 8.5f) : 45.0f;
    Memory::WriteFloat32(g.localPlayer + kActPos, RdF(yoshi + kActPos) + side * g.eatenDx);
    Memory::WriteFloat32(g.localPlayer + kActPos + 4, RdF(yoshi + kActPos + 4) + (in ? (g.eatenDx > 25.6f ? 17.4f : 18.5f) : 17.4f));
}

// Lives go by character (daPyMng_c::mRest[mPlayerType[n]]): the puppets are this player's character too,
// so a life for a puppet's number would be this player's. Another player's life is their game's.
extern "C" void Online_AddRest(CpuContext* ctx) {
    if (g.active && g.inCourse) {
        const uint32_t n = ctx->gpr[3];
        if (n >= 1 && n < kPuppetSlots && g.puppets[n].actor != 0) {
            OLOG("online: lives: +%d for puppet %u not ours (from %08X)\n", static_cast<int32_t>(ctx->gpr[4]), n, ctx->lr);
            return;
        }
        ODBG("online: lives: player %u +%d (from %08X)\n", n, static_cast<int32_t>(ctx->gpr[4]), ctx->lr);
    }
    func_80060460(ctx);
}

// A life lost (daPyMng_c::decRest, from dAcPy_c::initPlayerDownCommon): a stand-in that "dies" here (put
// somewhere deadly as a new area starts, before it is posed) is this player's character too, so its death
// would cost this player a life. Only this player's own death counts; the others' are their games'.
extern "C" void func_80060600(CpuContext* ctx);
extern "C" void Online_DecRest(CpuContext* ctx) {
    const uint32_t n = ctx->gpr[3];
    if (g.active && !g.coop && n >= 1 && n < kPuppetSlots) {
        if (g.decRestLogs < 20) {
            ++g.decRestLogs;
            OLOG("online: lives: stand-in %u's death not counted (from %08X)\n", n, ctx->lr);
        }
        return;
    }
    if (g.active && g.inCourse) OLOG("online: lives: we lose one (player %u)\n", n);
    func_80060600(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80060600, Online_DecRest, "Online_DecRest_80060600");

// A Yoshi brought along into the new area (dAcPy_c::setCreateAction: a Yoshi was ridden, by character):
// the stand-ins are this player's character too, but a stand-in's Yoshi is its own game's (it comes along
// there, and is shared from there). Made for them here it would stand far off below the area, the
// stand-in on it falling to its death. (No Yoshi: the caller goes on without one.)
extern "C" void func_8005E9A0(CpuContext* ctx);
extern "C" void Online_CreateYoshi(CpuContext* ctx) {
    // (Asked as the area starts, before the stand-ins are known here: by player number, this player being 0.)
    const uint32_t rider = ctx->gpr[5];
    const int no = InRam(rider) ? static_cast<int8_t>(Memory::Read8(rider + 909)) : -1;
    if (g.active && !g.coop && (PuppetIndex(rider) >= 0 || no > 0)) {
        OLOG("online: no Yoshi brought along for stand-in %d (its own game brings its own)\n", no);
        ctx->gpr[3] = 0;
        return;
    }
    func_8005E9A0(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x8005E9A0, Online_CreateYoshi, "Online_CreateYoshi_8005e9a0");

// Yoshis the game culls off the screen: not gone for good.
extern "C" void Online_DeleteCullingYoshi(CpuContext* ctx) {
    ++g.cullingYoshi;
    func_80060AB0(ctx);
    --g.cullingYoshi;
}
REGISTER_NATIVE_FUNCTION_AS(0x80060AB0, Online_DeleteCullingYoshi, "Online_DeleteCullingYoshi_80060ab0");
REGISTER_NATIVE_FUNCTION_AS(0x80060460, Online_AddRest, "Online_AddRest_80060460");

// ---- public ----

void StartFromEnvironment() {
    OnlineClient::Config config;
    if (!OnlineClient::LoadConfigFromEnvironment(config)) return;
    g_debug = std::getenv("NSMBW_ONLINE_DEBUG") != nullptr;
    if (!OnlineClient::Start(config)) return;
    g.active = true;
    g.ready = config.autoReady;
    g.proposal = config.course != kNoCourse ? config.course : 0;
    if (const char* v = std::getenv("NSMBW_ONLINE"); v != nullptr) {
        const char* ap = std::strstr(v, "autopilot=");
        if (ap != nullptr) g.autopilot = std::atoi(ap + 10);
        g.noDeathCheck = std::strstr(v, "olddeaths=1") != nullptr;
        if (std::strstr(v, "offline=1") != nullptr) {
            g.offline = true;
            g.pendingStart = g.proposal;
            OLOG("online: offline test: course %d-%d by the autopilot, nothing online in it\n", (g.proposal >> 8) + 1,
                 (g.proposal & 0xFF) + 1);
        }
        if (const char* tr = std::strstr(v, "trace="); tr != nullptr) g.traceProfile = static_cast<uint16_t>(std::atoi(tr + 6));
        g.tour = std::strstr(v, "tour=1") != nullptr;
        if (const char* a = std::strstr(v, "arena="); a != nullptr) g.arena = std::atoi(a + 6);
        if (const char* a = std::strstr(v, ";char="); a != nullptr) g.testChar = std::atoi(a + 6);
        if (const char* a = std::strstr(v, ";meteor="); a != nullptr) g.meteorKind = std::atoi(a + 8);
        if (const char* a = std::strstr(v, ";pow="); a != nullptr) g.startPower = std::atoi(a + 5);
        if (const char* a = std::strstr(v, ";tilewreck="); a != nullptr) g.tileWreck = static_cast<uint32_t>(std::atoi(a + 11));
        if (const char* a = std::strstr(v, ";centrekick="); a != nullptr) g.centreKick = static_cast<uint32_t>(std::atoi(a + 12));
        if (const char* a = std::strstr(v, ";life="); a != nullptr) g.bossLife = std::atoi(a + 6);
        if (std::strstr(v, ";carbump=0") != nullptr) g.carBumps = false;
        g.oneKey = std::strstr(v, ";onekey=1") != nullptr;
        if (const char* a = std::strstr(v, "stomp="); a != nullptr) g.stomp = std::atoi(a + 6);
        g.arenaStand = std::strstr(v, "stand=1") != nullptr;
        g.arenaRide = std::strstr(v, "ride=1") != nullptr;
        if (const char* a = std::strstr(v, ";set="); a != nullptr) g.arenaSet = std::atoi(a + 5);   // an event, set off every ten seconds in the first game
        if (const char* a = std::strstr(v, "boxes="); a != nullptr) g.arenaBoxes = std::max(1, std::atoi(a + 6));
        if (const char* a = std::strstr(v, "spots="); a != nullptr) {
            a += 6;
            for (;;) {
                char* end = nullptr;
                const float sx = std::strtof(a, &end);
                if (end == a || *end != ',') break;
                a = end + 1;
                const float sy = std::strtof(a, &end);
                g.arenaSpots.emplace_back(sx, sy);
                if (*end != '/') break;
                a = end + 1;
            }
            g.arenaBoxes = std::max<int>(1, static_cast<int>(g.arenaSpots.size()));
        }
        if (const char* a = std::strstr(v, "area="); a != nullptr) g.startArea = std::atoi(a + 5);
        if (const char* en = std::strstr(v, "entrance="); en != nullptr) g.startEntrance = std::atoi(en + 9);
        auto optPath = [&](const char* key) -> std::string {
            const char* at = std::strstr(v, key);
            if (at == nullptr) return {};
            std::string text(at + std::strlen(key));
            return text.substr(0, text.find(';'));
        };
        if (const std::string path = optPath("record="); !path.empty()) {
            g.recordFile = std::fopen(path.c_str(), "wb");
            OLOG("online: recording our remote in courses to %s%s\n", path.c_str(), g.recordFile ? "" : " (cannot open)");
        }
        if (const std::string path = optPath("replay="); !path.empty()) {
            if (std::FILE* in = std::fopen(path.c_str(), "rb")) {
                uint32_t head[2];
                long long wall = 0;
                WiiRemoteInput::KpadSample sample;
                while (std::fread(head, sizeof head, 1, in) == 1 && std::fread(&wall, sizeof wall, 1, in) == 1 &&
                       std::fread(&sample, sizeof sample, 1, in) == 1) {
                    g.replay.emplace_back(wall, sample);
                }
                std::fclose(in);
            }
            g.replayBase = std::atoll(optPath("replaybase=").c_str());
            g.replayAt = std::atoll(optPath("replayat=").c_str());
            if (g.replayBase == 0 && !g.replay.empty()) g.replayBase = g.replay.front().first;
            OLOG("online: replaying %zu recorded frames from %s: recorded %lld ms after the base, from %lld\n",
                 g.replay.size(), path.c_str(), g.replay.empty() ? 0LL : g.replay.front().first - g.replayBase, g.replayAt);
        }
        if (std::strstr(v, "coop=1") != nullptr) {
            g.coop = true;
            OLOG("online: testing: a couch co-op game (player 2 on remote 2)\n");
        }
        if (const char* sc = std::strstr(v, "script="); sc != nullptr) {
            std::string text(sc + 7);
            text = text.substr(0, text.find(';'));
            size_t at = 0;
            while (at < text.size()) {
                size_t end = text.find_first_of(",/", at);
                if (end == std::string::npos) end = text.size();
                unsigned entry = 0, frame = 0;
                char action[16] = {};
                if (std::sscanf(text.substr(at, end - at).c_str(), "%u:%u:%15s", &entry, &frame, action) == 3) {
                    g.script.push_back({entry, frame, action});
                }
                at = end + 1;
            }
            for (const auto& st : g.script) OLOG("online: test step: entry %u frame %u %s\n", st.entry, st.frame, st.action.c_str());
        }
    }
}

bool Active() { return g.active; }

bool Start(const std::string& server, const std::string& room, const std::string& name) {
    if (g.active) return true;
    OnlineClient::Config config;
    config.server = server;
    if (!room.empty()) config.room = room;
    config.name = name;
    if (!OnlineClient::Start(config)) return false;
    g.localSlot = -1;
    for (int& s : g.puppetServer) s = -1;
    for (uint32_t& c : g.clearedCourse) c = kNoCourse;
    g.ready = false;
    if (g.proposal == kNoCourse) g.proposal = 0;
    g.pendingStart = kNoCourse;
    g.startTries = 0;
    g.active = true;
    return true;
}

void Stop() {
    if (!g.active) return;
    if (g.inCourse) {   // (the button is only on the file select, so not in one: but nothing left behind)
        g.inCourse = false;
        for (Puppet& p : g.puppets) p = Puppet();
        RestorePlayerTypes();
    }
    g.active = false;
    g.localSlot = -1;
    for (int& s : g.puppetServer) s = -1;
    g.ready = false;
    g.pendingStart = kNoCourse;
    OnlineClient::Stop();
}

// Testing (NSMBW_TEST_DEMO=<n>): the title's demo replays are all replay n (0: 5-3), in their shuffled
// order table (dScStage_c::setTitleReplayRandomTable, 15 bytes at 0x803741BC; startTitle reads entry
// [count] of it, then the (world, level) pair at 0x802F49D0 + 2n).
void ForceTitleDemo() {
    static const int n = [] {
        const char* v = std::getenv("NSMBW_TEST_DEMO");
        return v != nullptr ? std::atoi(v) : -1;
    }();
    if (n < 0 || n > 14) return;
    for (uint32_t i = 0; i < 15; ++i) Memory::Write8(0x803741BCu + i, static_cast<uint8_t>(n));
}

// ---- the other players on Newer's world map ----
// Everyone's game sends where its figure is on the map (ReadMap: a state with no course). A game on the same
// map makes one more figure (daWMPlayer_c, the map's own actor) for each of the others, as their character,
// and poses it from that. Only the map's own figure runs the paths, the camera and the sounds.
// Standing on the same space, they line up behind this game's own player, as couch co-op's do: back along the
// path it came by (each game puts its own player at the head of the line).
extern "C" void func_80E09E24(CpuContext* ctx);   // daWMPlayer_c::onCreate
extern "C" void func_80E0A1D4(CpuContext* ctx);   // onDelete
extern "C" void func_80E0A228(CpuContext* ctx);   // onExecute
extern "C" void func_80E11BFC(CpuContext* ctx);   // dWMPathManager_c::execute
#ifndef NSMBW_NEWER_CODE   // a build of the disc's own game has none of Newer's code: never called there
extern "C" void func_80E09E24(CpuContext*) {}
extern "C" void func_80E0A1D4(CpuContext*) {}
extern "C" void func_80E0A228(CpuContext*) {}
extern "C" void func_80E11BFC(CpuContext*) {}
#endif
namespace {
constexpr uint32_t kMapScene = 0x80E675E8u, kMapFigure = 0x80E67B2Cu;     // the instances
constexpr uint32_t kMapPaths = 304;                                       // the scene's dWMPathManager_c
constexpr uint32_t kPathMoving = 5, kPathNode = 8, kPathCurrent = 104;
constexpr uint32_t kFigPos = 172, kFigScale = 220, kFigAngleY = 258, kFigShown = 292, kFigModels = 296, kFigAnim = 300,
                   kFigAnimRate = 304, kFigAnimBlend = 308, kFigEffect = 316, kFigSound = 324, kFigJumpY = 336,
                   kFigSpinning = 808, kFigTurnTo = 810;
constexpr uint32_t kFnFigStartAnim = 0x80E0A5D8u, kFnFigBindPats = 0x80E0A6F0u, kFnCreateChild = 0x80162B00u;
constexpr uint32_t kGameHeap = 0x80377C48u, kFnHeapAllocatable = 0x802B9640u;
constexpr uint32_t kMapFigureRoom = 0x100000;       // left in the game's heap before another figure is made
constexpr uint32_t kMapFigureTag = 0x4F4E4C00u;     // the settings of a figure made here (+ the player's slot)
constexpr float kLineGap = 28.0f;                   // between two in the line (a space is about 36 across)
constexpr float kLineStep = 2.5f;                   // how fast they walk to their place in it, a frame
constexpr float kLineNear = 45.0f;                  // coming to the space: this near, they begin to go to it
constexpr uint32_t kWalkAnim = 2;

struct MapFigure {
    uint32_t actor = 0;
    uint8_t character = 0;
    int power = -1;
    bool deleting = false;
    float off[2] = {};       // from where their game has them to their place in the line here
    float distance = 0;      // to our space, the frame before
    int place = 0;           // in the line (0: not in it), for the log
    uint32_t retryAt = 0;
};
struct MapState {
    MapFigure figures[OnlineProto::kMaxPlayers];
    uint32_t own = 0;        // the map's own figure, seen running
    uint32_t frames = 0;     // it has run for
    uint32_t key = 0;        // which map this is (its spaces)
    int making = -1;         // the slot whose figure is being made
    uint32_t makingActor = 0;
    bool driving = false;    // running one of theirs: no path manager
};
MapState g_map;

int MapSlotOf(uint32_t figure) {
    if (figure == 0) return -1;
    if (g_map.makingActor == figure) return g_map.making;
    for (int i = 0; i < OnlineProto::kMaxPlayers; ++i) if (g_map.figures[i].actor == figure) return i;
    return -1;
}
int16_t MapS16(uint32_t a) { return static_cast<int16_t>(Memory::Read16(a)); }

// The same on every game with this map open: where its spaces are.
uint32_t MapKey(uint32_t paths) {
    const uint32_t layer = Memory::Read32(paths);
    if (!InMem(layer)) return 0;
    const uint32_t count = Memory::Read32(layer + 8), nodes = Memory::Read32(layer + 12);
    if (count == 0 || count > 2000 || !InMem(nodes)) return 0;
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t node = Memory::Read32(nodes + 4 * i);
        if (!InMem(node)) return 0;
        h = (h ^ Memory::Read32(node)) * 16777619u;
    }
    return h | 1u;
}

struct MapSpot {
    bool standing = false;
    float node[2] = {};
    float back[2] = {0.0f, 1.0f};   // where the line goes: the way it came
};
MapSpot OwnSpot(uint32_t paths, uint32_t figure) {
    MapSpot r;
    const uint32_t node = Memory::Read32(paths + kPathNode);
    if (!InMem(node)) return r;
    r.node[0] = MapS16(node);
    r.node[1] = -static_cast<float>(MapS16(node + 2));
    r.standing = Memory::Read8(paths + kPathMoving) == 0 && std::fabs(RdF(figure + kFigPos) - r.node[0]) < 4.0f &&
                 std::fabs(RdF(figure + kFigPos + 4) - r.node[1]) < 4.0f;
    // The path it came by, if it is one of this space's; else (just come to the map) the first open one.
    const uint32_t came = Memory::Read32(paths + kPathCurrent);
    uint32_t path = 0;
    for (int i = 0; i < 4; ++i) {
        const uint32_t p = Memory::Read32(node + 4 + 4 * i);
        if (!InMem(p)) continue;
        if (p == came) { path = p; break; }
        if (path == 0 && Memory::Read8(p + 16) != 0) path = p;
    }
    if (path != 0) {
        const uint32_t start = Memory::Read32(path), end = Memory::Read32(path + 4);
        const uint32_t other = start == node ? end : start;
        if (InMem(other)) {
            const float dx = MapS16(other) - r.node[0], dy = -static_cast<float>(MapS16(other + 2)) - r.node[1];
            const float len = std::sqrt(dx * dx + dy * dy);
            if (len > 1.0f) { r.back[0] = dx / len; r.back[1] = dy / len; }
        }
    }
    return r;
}

uint32_t MapFigureModel(uint32_t figure) {
    const uint32_t models = Memory::Read32(figure + kFigModels);
    const uint32_t model = InMem(models) ? Memory::Read32(models + 4) : 0;
    return InMem(model) ? model : 0;
}

#ifndef NSMBW_NEWER_CODE
void PlainMapTick(PlayerState& s);
#endif
// Our own figure, for the others (a state with no course; stageFrames says which map, 0 none).
void ReadMap(PlayerState& s) {
    if (Memory::Read16(kNowScene) != kSceneWorldMap || g_map.own == 0 || g_map.key == 0) return;
    const uint32_t scene = Memory::Read32(kMapScene), fig = g_map.own;
    if (!InMem(scene) || !InMem(fig) || Memory::Read32(kMapFigure) != fig) return;
    if (Memory::Read8(fig + kFigShown) == 0 || Memory::Read8(scene + 551) != 0) return;   // not drawn (in a pipe...)
    const MapSpot spot = OwnSpot(scene + kMapPaths, fig);
    s.stageFrames = g_map.key;
    s.autoFlags = spot.standing ? kAutoOnGround : 0;
    for (int i = 0; i < 2; ++i) { s.autoPos[i] = spot.node[i]; s.scroll[i] = spot.back[i]; }
    for (int i = 0; i < 3; ++i) s.pos[i] = RdF(fig + kFigPos + 4 * i);
    s.pos[1] += RdF(fig + kFigJumpY);
    s.speed[0] = RdF(fig + kFigScale);
    s.rot[1] = MapS16(fig + kFigAngleY);
    s.anim = static_cast<uint16_t>(Memory::Read32(fig + kFigAnim));
    s.animRate = RdF(fig + kFigAnimRate);
    s.animFrame = RdF(fig + kFigAnimBlend);
    if (const uint32_t model = MapFigureModel(fig)) s.powerup = Memory::Read8(model + 338);
}

void DeleteMapFigure(int slot) {
    MapFigure& f = g_map.figures[slot];
    if (f.actor == 0 || f.deleting) return;
    f.deleting = true;
    Memory::Write8(f.actor + kFigShown, 0);
    GuestCall del;
    del.c->gpr[3] = f.actor;
    del.Run(0x80162510u);
}

void MakeMapFigure(int slot, uint8_t character, uint32_t scene) {
    MapFigure& f = g_map.figures[slot];
    f.retryAt = g_map.frames + 600;   // (if this one fails)
    const uint32_t heap = Memory::Read32(kGameHeap);
    if (!InMem(heap)) return;
    GuestCall room;
    room.c->gpr[3] = heap;
    room.c->gpr[4] = 32;
    const uint32_t left = room.Run(kFnHeapAllocatable);
    // Its model's file, looked up as the model does (dPyMdl, 0x800D32F0).
    static constexpr uint32_t kFileNames[4] = {0x802F1080u, 0x802F10B8u, 0x802F0D80u, 0x802F0D80u};
    GuestCall file;
    file.c->gpr[3] = Memory::Read32(file.c->gpr[13] - 22088) + 4;
    file.c->gpr[4] = Memory::Read32(kFileNames[character]);
    file.c->gpr[5] = 0x80317B08u;
    const bool loaded = file.Run(0x800DF180u) != 0;
    if (left < kMapFigureRoom || !loaded) {
        OLOG("online: map: no figure for player %d (character %u%s, %u KB left)\n", slot + 1, character,
             loaded ? "" : ", its file not loaded", left / 1024);
        return;
    }
    const uint32_t own = Memory::Read32(kMapFigure);
    g_map.making = slot;
    f = MapFigure();
    f.character = character;
    f.retryAt = g_map.frames + 600;
    GuestCall make;
    make.c->gpr[3] = 660;     // the figure's profile
    make.c->gpr[4] = scene;
    make.c->gpr[5] = kMapFigureTag | static_cast<uint32_t>(slot);
    make.c->gpr[6] = 2;       // (an actor, as the map makes its own)
    const uint32_t actor = make.Run(kFnCreateChild);
    Memory::Write32(kMapFigure, own);   // (its constructor made itself the map's figure)
    g_map.making = -1;
    g_map.makingActor = 0;
    if (!InMem(actor) || MapFigureModel(actor) == 0) {
        OLOG("online: map: player %d's figure could not be made\n", slot + 1);
        if (InMem(actor)) { f.actor = actor; DeleteMapFigure(slot); }
        return;
    }
    f.actor = actor;
    Memory::Write8(actor + kFigShown, 0);   // until posed
    room.c->gpr[3] = heap;
    room.c->gpr[4] = 32;
    OLOG("online: map: player %d's figure made (character %u), %u KB left of %u\n", slot + 1, character,
         room.Run(kFnHeapAllocatable) / 1024, left / 1024);
}

// Once a frame, from the map's own figure: the others' made, posed, lined up.
void MapOthers(uint32_t own) {
    const uint32_t scene = Memory::Read32(kMapScene);
    if (!InMem(scene)) return;
    const uint32_t paths = scene + kMapPaths;
    if (g_map.own != own) { g_map.own = own; g_map.frames = 0; g_map.key = 0; }
    ++g_map.frames;
    if (g_map.key == 0) g_map.key = MapKey(paths);
    if (g_map.key == 0) return;
    const MapSpot spot = OwnSpot(paths, own);

    OnlineClient::View view;
    OnlineClient::GetView(view);
    const double now = OnlineClient::NowMs();
    Pose pose[OnlineProto::kMaxPlayers];
    bool here[OnlineProto::kMaxPlayers] = {}, standing[OnlineProto::kMaxPlayers] = {};
    for (int i = 0; i < OnlineProto::kMaxPlayers; ++i) {
        MapFigure& f = g_map.figures[i];
        const OnlineClient::PeerView& p = view.peers[i];
        const bool there = i != view.localSlot && p.connected;
        if (there && PeerPose(p, now, pose[i])) {
            const PlayerState& s = pose[i].s;
            here[i] = s.course == kNoCourse && s.stageFrames == g_map.key && s.character <= 3 &&
                      std::isfinite(s.pos[0]) && std::isfinite(s.pos[1]);
            standing[i] = here[i] && (s.autoFlags & kAutoOnGround) != 0;
        }
        if (f.actor != 0 && (!there || (here[i] && f.character != pose[i].s.character))) DeleteMapFigure(i);
        if (here[i] && f.actor == 0 && g_map.frames >= 30 && g_map.frames >= f.retryAt) {
            MakeMapFigure(i, pose[i].s.character, scene);
        }
    }

    if (g_map.frames % 300 == 60 && g_map.frames < 18000) {
        std::string text;
        for (int i = 0; i < OnlineProto::kMaxPlayers; ++i) {
            if (i == view.localSlot || !view.peers[i].connected) continue;
            const MapFigure& f = g_map.figures[i];
            char line[128];
            std::snprintf(line, sizeof(line), "; player %d map %08X %s at %.0f,%.0f%s", i + 1, pose[i].s.stageFrames,
                          !here[i] ? "not here" : f.actor == 0 ? "no figure" : "shown", pose[i].s.pos[0], pose[i].s.pos[1],
                          standing[i] ? " standing" : "");
            text += line;
        }
        OLOG("online: map: %08X, we are at %.0f,%.0f%s (drawn %u)%s\n", g_map.key, RdF(own + kFigPos), RdF(own + kFigPos + 4),
             spot.standing ? " standing" : "", Memory::Read8(own + kFigShown), text.c_str());
    }

    auto sameSpace = [](const float* a, const float* b) { return std::fabs(a[0] - b[0]) < 1.0f && std::fabs(a[1] - b[1]) < 1.0f; };
    const float ownY = RdF(own + kFigPos + 4), ownZ = RdF(own + kFigPos + 8);
    for (int i = 0; i < OnlineProto::kMaxPlayers; ++i) {
        MapFigure& f = g_map.figures[i];
        if (f.actor == 0 || f.deleting) continue;
        const uint32_t a = f.actor;
        if (!here[i]) {
            Memory::Write8(a + kFigShown, 0);
            f.off[0] = f.off[1] = 0.0f;
            f.place = 0;
            continue;
        }
        const PlayerState& s = pose[i].s;
        // Their place: behind whoever leads on their space (us, or the first of them), in the order of the room.
        const float dx = s.pos[0] - spot.node[0], dy = s.pos[1] - spot.node[1];
        const float distance = std::sqrt(dx * dx + dy * dy);
        const bool coming = !standing[i] && spot.standing && distance < kLineNear && distance < f.distance;
        const bool withUs = spot.standing && ((standing[i] && sameSpace(s.autoPos, spot.node)) || coming);
        f.distance = distance;
        const float* back = spot.back;
        int place = withUs ? 1 : 0;
        for (int j = 0; j < i; ++j) {
            if (!standing[j] || !(withUs ? sameSpace(pose[j].s.autoPos, spot.node)
                                         : standing[i] && sameSpace(pose[j].s.autoPos, s.autoPos))) continue;
            if (!withUs && place == 0) back = pose[j].s.scroll;
            ++place;
        }
        const float share = coming ? 1.0f - distance / kLineNear : 1.0f;
        const float want[2] = {back[0] * kLineGap * place * share, back[1] * kLineGap * place * share};
        const bool wasHidden = Memory::Read8(a + kFigShown) == 0;
        float step[2] = {want[0] - f.off[0], want[1] - f.off[1]};
        const float len = std::sqrt(step[0] * step[0] + step[1] * step[1]);
        if (!std::isfinite(len)) continue;
        if (!wasHidden && len > kLineStep) { step[0] *= kLineStep / len; step[1] *= kLineStep / len; }
        f.off[0] += step[0];
        f.off[1] += step[1];
        if (f.place != place && !coming) {
            f.place = place;
            OLOG("online: map: player %d %s\n", i + 1, place == 0 ? "on their own" : ("number " + std::to_string(place) + " in the line").c_str());
        }

        const float x = s.pos[0] + f.off[0], y = s.pos[1] + f.off[1];
        Memory::WriteFloat32(a + kFigPos, x);
        Memory::WriteFloat32(a + kFigPos + 4, y);
        // Higher up the map: further back, so that those in front are drawn over them.
        Memory::WriteFloat32(a + kFigPos + 8, ownZ - std::clamp((y - ownY) * 1.5f, -90.0f, 90.0f) - 4.0f * static_cast<float>(i + 1));
        const float scale = std::isfinite(s.speed[0]) ? std::clamp(s.speed[0], 0.0f, 4.0f) : 1.6f;
        for (int k = 0; k < 3; ++k) Memory::WriteFloat32(a + kFigScale + 4 * k, scale);
        Memory::WriteFloat32(a + kFigJumpY, 0.0f);
        Memory::Write8(a + kFigEffect, 0);
        Memory::Write8(a + kFigSound, 0);
        Memory::Write8(a + kFigSpinning, 0);

        const uint32_t model = MapFigureModel(a);
        if (model != 0 && f.power != s.powerup && s.powerup <= 6) {
            f.power = s.powerup;
            GuestCall power;
            power.c->gpr[3] = model;
            power.c->gpr[4] = s.powerup;
            power.Run(Memory::Read32(Memory::Read32(model) + 48));
            GuestCall pats;
            pats.c->lr = 0;
            pats.c->gpr[3] = a;
            pats.Run(kFnFigBindPats);
        }
        const bool stepping = standing[i] && !wasHidden && len > 0.5f;   // walking to their place in the line
        int16_t turn = s.rot[1];
        uint32_t anim = s.anim;
        float rate = s.animRate, blend = s.animFrame;
        if (stepping) {
            turn = static_cast<int16_t>(static_cast<int32_t>(std::atan2(step[0], -step[1]) * (32768.0f / 3.14159265f)));
            anim = kWalkAnim;
            rate = 2.0f;
            blend = 10.0f;
        }
        Memory::Write16(a + kFigTurnTo, static_cast<uint16_t>(turn));
        if (wasHidden) Memory::Write16(a + kFigAngleY, static_cast<uint16_t>(turn));
        if (anim < 0x200 && std::isfinite(rate) && std::isfinite(blend)) {
            GuestCall start;   // (does nothing if it is playing already)
            start.c->gpr[3] = a;
            start.c->gpr[4] = anim;
            start.c->fpr[1].d = rate;
            start.c->fpr[2].d = blend;
            start.c->fpr[3].d = 0.0;
            start.Run(kFnFigStartAnim);
        }
        Memory::Write8(a + kFigShown, 1);
    }
}
}  // namespace

int MapFigureCharacter(uint32_t figure) {
    const int slot = figure != 0 ? MapSlotOf(figure) : g_map.makingActor != 0 ? g_map.making : -1;
    return slot >= 0 ? g_map.figures[slot].character : -1;
}
uint32_t MapFigureBeingMade() { return g_map.makingActor; }

extern "C" void Online_MapFigureCreate(CpuContext* ctx) {
    const uint32_t figure = ctx->gpr[3];
    const uint32_t settings = Memory::Read32(figure + 4);
    if ((settings & 0xFFFFFF00u) == kMapFigureTag && (settings & 0xFFu) < OnlineProto::kMaxPlayers) {
        g_map.making = static_cast<int>(settings & 0xFFu);
        g_map.makingActor = figure;
        func_80E09E24(ctx);
        g_map.makingActor = 0;
        return;
    }
    g_map = MapState();   // the map's own: a map just opened, with nobody else's on it
    func_80E09E24(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80E09E24, Online_MapFigureCreate, "Online_MapFigureCreate_80e09e24");

extern "C" void Online_MapFigureDelete(CpuContext* ctx) {
    const uint32_t figure = ctx->gpr[3];
    const int slot = MapSlotOf(figure);
    if (slot >= 0) {
        const uint32_t retry = g_map.figures[slot].retryAt;
        g_map.figures[slot] = MapFigure();
        g_map.figures[slot].retryAt = std::min(retry, g_map.frames + 10);
    } else if (figure == g_map.own) {
        g_map.own = 0;
    }
    func_80E0A1D4(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80E0A1D4, Online_MapFigureDelete, "Online_MapFigureDelete_80e0a1d4");

extern "C" void Online_MapFigureExecute(CpuContext* ctx) {
    const uint32_t figure = ctx->gpr[3];
    if (MapSlotOf(figure) < 0) {
        func_80E0A228(ctx);
        if (g.active && figure == Memory::Read32(kMapFigure)) MapOthers(figure);
        return;
    }
    const uint32_t item = Memory::Read32(0x80354E80u);   // (this game's player's Starman is not theirs)
    Memory::Write32(0x80354E80u, item & ~1u);
    g_map.driving = true;
    func_80E0A228(ctx);
    g_map.driving = false;
    Memory::Write32(0x80354E80u, item);
}
REGISTER_NATIVE_FUNCTION_AS(0x80E0A228, Online_MapFigureExecute, "Online_MapFigureExecute_80e0a228");

extern "C" void Online_MapPathExecute(CpuContext* ctx) {
    if (!g_map.driving) func_80E11BFC(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80E11BFC, Online_MapPathExecute, "Online_MapPathExecute_80e11bfc");

// ---- Enemies that take several hits ----
// Each game counted only the hits it saw itself. Now a hit by our player (or, on an enemy this game runs, by
// anything in the course) is told as it lands: how much, and how hurt the enemy is after it. The others take the
// same off theirs. Said again now and then by the game that runs it, for one who has just come in. Never told or
// taken as far as beaten: a defeat goes round as it always has (ReportKill).
// Another player's fireball shown here, or a hit a followed copy takes by itself, does not count (its own game
// tells of it): it is taken back.
struct HitCounter {
    uint32_t at;      // where: in the actor, in what +1528 points to (dEnBoss_c's life), or in memory
    uint8_t size;     // bytes
    int8_t dir;       // +1 counts hits, -1 counts what is left
    int32_t last;     // the furthest it goes with the enemy not beaten
    uint8_t where;    // 0 the actor, 1 dEnBoss_c's life, 2 memory
    const char* name;
};
const HitCounter* CounterOf(uint32_t actor) {
    static const std::unordered_map<uint32_t, HitCounter> byClass = {   // by the class's vtable
        {0x80E5F048u, {1920, 1, +1, 100, 0, "Shy Guy"}},
        {kCaptainBowserVt, {1324, 4, -1, -1, 0, "Captain Bowser"}},   // (the last hit, below 0, is told as well: BowserReacts)
        {0x80E60520u, {1324, 4, +1, 2, 0, "Dreidel"}},
        {0x80E607A0u, {1704, 4, +1, 11, 0, "Podouble"}},
        {0x80E60A20u, {1324, 4, +1, 14, 0, "Samurai Guy"}},
        {0x80E60F20u, {1552, 4, -1, 1, 0, "Balboa"}},
        {0x80E616A0u, {1549, 1, +1, 14, 0, "Fuzzy Bear"}},
        {0x80E61920u, {2392, 1, -1, 1, 0, "Mega Goomba"}},
        {0x80B7E730u, {0x80E597E8u, 4, -1, 0, 2, "Bowser"}},
    };
    static const HitCounter bossLife = {4, 4, -1, 1, 1, "boss"};
    static const std::unordered_map<uint32_t, HitCounter> byFire = {    // by its fireball callback (vtable +304)
        {0x80033A30u, {1864, 2, -1, 1, 0, "big Goomba"}},
        {0x809CA620u, {1568, 4, -1, 0, 0, "fireproof enemy"}},
        {0x80A31D20u, {1914, 2, -1, 1, 0, "big Piranha Plant"}},
        {0x80A325A0u, {1912, 2, -1, 1, 0, "big fire Piranha Plant"}},
    };
    const uint32_t vt = InRam(actor) ? Memory::Read32(actor + 0x60) : 0;
    if (!InRam(vt)) return nullptr;
    static std::unordered_map<uint32_t, const HitCounter*> known;
    auto it = known.find(vt);
    if (it != known.end()) return it->second;
    const HitCounter* c = nullptr;
    if (auto k = byClass.find(vt); k != byClass.end()) {
        c = &k->second;
    } else if (Memory::Read32(vt + 752) != 0) {
        // dEnBoss_c's own hit callbacks (star, spin, ground pound, shell, fire) in any of its slots.
        for (const auto& [slot, fn] : {std::pair<uint32_t, uint32_t>{260, 0x80099AF0u}, {272, 0x800998D0u}, {284, 0x80099690u},
                                       {300, 0x800993C0u}, {304, 0x80099060u}}) {
            if (Memory::Read32(vt + slot) == fn) c = &bossLife;
        }
    }
    if (c == nullptr) {
        if (auto k = byFire.find(Memory::Read32(vt + 304)); k != byFire.end()) c = &k->second;
    }
    if (c != nullptr) OLOG("online: profile %u (%s) takes several hits: shared\n", Profile(actor), c->name);
    return known[vt] = c;
}
uint32_t CounterAt(uint32_t actor, const HitCounter& c) {
    if (c.where == 2) return c.at;
    if (c.where == 0) return actor + c.at;
    const uint32_t life = Memory::Read32(actor + 1528);
    return InRam(life) ? life + c.at : 0;
}
int32_t ReadCounter(uint32_t at, const HitCounter& c) {
    return c.size == 1 ? Memory::Read8(at) : c.size == 2 ? Memory::Read16(at) : static_cast<int32_t>(Memory::Read32(at));
}
void WriteCounter(uint32_t at, const HitCounter& c, int32_t v) {
    if (c.size == 1) Memory::Write8(at, static_cast<uint8_t>(v));
    else if (c.size == 2) Memory::Write16(at, static_cast<uint16_t>(v));
    else Memory::Write32(at, static_cast<uint32_t>(v));
}

void TellHits(uint64_t key, int32_t value, int32_t hit, bool solid = false) {
    Event e;
    e.type = kEvShot;   // live only (the server passes it on as one)
    e.course = g.course;
    e.a = static_cast<uint32_t>(g.area) << 24;
    e.b = kBossHitTag | (solid ? 1u : 0u);
    e.c = static_cast<uint32_t>(key >> 32);
    e.d = static_cast<uint32_t>(key);
    e.e = static_cast<uint32_t>(value);
    e.f = static_cast<uint32_t>(hit);
    OnlineClient::SendEvent(e);
}

constexpr uint32_t kBossSafe = 90;   // frames a boss just hit is safe from the other players

// How far into Captain Bowser's end a state of his is. (It plays by itself in each game: never back.)
int BowserEnd(uint32_t actor, uint32_t state) {
    if (Memory::Read32(actor + 0x60) != kCaptainBowserVt) return 0;
    const std::string name = StateName(state);
    return name.find("::StateID_PanToExit") != std::string::npos ? 3 : name.find("::StateID_Outro") != std::string::npos ? 2
           : name.find("::StateID_FinalAttack") != std::string::npos ? 1 : 0;
}
// On its way out: the game's own defeat of it is running.
bool BossInDefeat(uint32_t actor) {
    if (Memory::Read8(actor + kEnDead) != 0) return true;
    if (Memory::Read32(actor + 0x60) == kCaptainBowserVt && Memory::Read8(actor + 5932) != 0) return true;   // (his last roar)
    const std::string name = StateName(EnemyState(actor));
    const size_t at = name.find("::StateID_");
    if (at == std::string::npos) return false;
    for (const char* n : {"Die", "Dead", "Outro", "Escape", "PanToExit", "FinalAttack"}) {
        if (name.find(n, at) != std::string::npos) return true;
    }
    return false;
}

// A boss beaten in another player's game: beaten here too, by the game's own way, so that the course ends here.
void BeatBosses() {
    for (auto it = g.beatenBy.begin(); it != g.beatenBy.end();) {
        const uint64_t key = it->first;
        auto f = g.keyToFlag.find(key);
        auto a = f == g.keyToFlag.end() ? g.flagToActor.end() : g.flagToActor.find(f->second);
        if (a == g.flagToActor.end() || !InRam(a->second) || Memory::Read32(a->second + kActSpawnFlag) != a->first) {
            it = g.beatenBy.erase(it);
            continue;
        }
        const uint32_t actor = a->second;
        if (IsBoss(actor) && !BossSettled(actor)) { ++it; continue; }
        const int by = it->second;
        it = g.beatenBy.erase(it);
        if (BossInDefeat(actor)) continue;
        const HitCounter* c = CounterOf(actor);
        const uint32_t life = c != nullptr && c->where == 1 ? CounterAt(actor, *c) : 0;
        const char* how = "left to its own end";
        g.applyingRemote = true;
        if (life != 0) {   // dEnBoss_c: landed on, with a last bit of life left (fumiProc)
            Memory::Write32(life, 1);
            GuestCall call;
            call.c->gpr[3] = actor;
            call.c->gpr[4] = g.localPlayer;
            call.Run(0x80098D90u);
            how = "its last hit here";
        } else {           // Newer's: into the state that ends it
            static const std::pair<const char*, uint32_t> outros[] = {
                {"daFuzzyBear_c", 0x80E685FCu}, {"daEnMegaDosun_c", 0x80E687FCu}, {"daRamboo_c", 0x80E6893Cu},
                {"daBalboa_c", 0x80E68AFCu}, {"daSamurshai", 0x80E68EBCu}, {"daPodouble", 0x80E6903Cu},
                {"daDreidel", 0x80E692BCu}, {"daCaptainBowser", 0x80E6953Cu}};
            const std::string name = StateName(EnemyState(actor));
            const std::string cls = name.substr(0, name.find("::"));
            uint32_t to = 0;
            for (const auto& [n, id] : outros) if (cls == n) to = id;
            const uint32_t vt = Memory::Read32(actor + 0x60);
            const uint32_t change = InRam(vt) ? Memory::Read32(vt + 212) : 0;
            GuestCall call;
            call.c->gpr[3] = actor;
            if (to != 0 && InRam(change)) {
                call.c->gpr[4] = to;
                call.Run(change);
                how = "its end begins here";
            } else if (cls == "daMegaGoomba_c") {   // (an enemy, only: nothing waits for it)
                call.c->gpr[4] = 1;
                call.Run(kFnDeleteActor);
                how = "gone";
            }
        }
        g.applyingRemote = false;
        OLOG("online: boss %012llX beaten in player %d's game: %s (%s)\n", static_cast<unsigned long long>(key), by + 1, how,
             StateName(EnemyState(actor)).c_str());
    }
}

// Captain Bowser's rocks and fire: thrown in the game that runs him (Online_Construct lets no other one make its own), of a
// kind and at a speed picked at random as they set off; the others get the same, at the same speed.
void ThrowTick() {
    const auto find = [](uint32_t id) {
        GuestCall f;
        f.c->gpr[3] = id;
        const uint32_t a = f.Run(kFnSearchBaseById);
        return InRam(a) && Memory::Read8(a + 10) == 1 ? a : 0u;
    };
    for (Game::FireTold& f : g.firesToTell) {
        const uint32_t a = find(f.id);
        if (a == 0) continue;
        f.e.g = Memory::Read32(a + kFireTarget);
        f.e.j = Memory::Read32(a + kFireTarget + 4);
        OnlineClient::SendEvent(f.e);
    }
    g.firesToTell.clear();
    for (auto it = g.throwsToTell.begin(); it != g.throwsToTell.end();) {
        const uint32_t a = find(it->id);
        if (a == 0 && g.seq - it->at < 10) { ++it; continue; }
        if (a != 0) {
            Event e;
            e.type = kEvShot;   // live only
            e.course = g.course;
            g.throwCount = (g.throwCount + 1) & 0xFFFFFF;
            g.thrown[it->id] = static_cast<uint32_t>(g.localSlot) << 24 | g.throwCount;
            e.a = static_cast<uint32_t>(g.area) << 24 | g.throwCount;
            e.b = kBowserThrowTag | it->profile;
            e.c = it->settings;
            e.d = Memory::Read32(a + kActPos);
            e.e = Memory::Read32(a + kActPos + 4);
            e.f = Memory::Read32(a + kActSpeed);
            e.g = Memory::Read32(a + kActSpeed + 4);
            OnlineClient::SendEvent(e);
            if (g.shotLogs++ < 60) OLOG("online: Bowser throws %u (%08X) at %.1f,%.1f: told\n", it->profile, it->settings, RdF(a + kActSpeed), RdF(a + kActSpeed + 4));
        }
        it = g.throwsToTell.erase(it);
    }
    for (auto it = g.throwsToSet.begin(); it != g.throwsToSet.end();) {
        const uint32_t a = find(it->id);
        if (a == 0 && g.seq - it->at < 10) { ++it; continue; }
        if (a != 0) {
            Memory::WriteFloat32(a + kActPos, it->x);   // (as it is made it is put a way off from where it was asked for: twice, from the place told)
            Memory::WriteFloat32(a + kActPos + 4, it->y);
            Memory::WriteFloat32(a + kActSpeed, it->vx);
            Memory::WriteFloat32(a + kActSpeed + 4, it->vy);
        }
        it = g.throwsToSet.erase(it);
    }
}
void ApplyThrow(const Event& e) {
    if (g.tearingDown || g.coop || !g.inCourse || e.course != g.course || (e.a >> 24) != g.area || g.introPhase == 1) return;
    const uint16_t profile = static_cast<uint16_t>(e.b);
    if (profile != kProfileBowserRock && profile != kProfileBowserFire) return;
    const uint32_t number = static_cast<uint32_t>(e.slot) << 24 | (e.a & 0xFFFFFF);
    if (g.throwsBroken.count(number) != 0) return;   // (broken on another player already)
    uint32_t bowser = 0;
    for (const auto& [flag, actor] : g.flagToActor) {
        if (InRam(actor) && Memory::Read32(actor + kActSpawnFlag) == flag && Memory::Read32(actor + 0x60) == kCaptainBowserVt) bowser = actor;
    }
    if (bowser == 0 || !BossSettled(bowser)) return;
    GuestCall call;
    const uint32_t pos = call.Scratch(0);
    Memory::Write32(pos, e.d);
    Memory::Write32(pos + 4, e.e);
    Memory::Write32(pos + 8, Memory::Read32(bowser + kActPos + 8));
    call.c->gpr[3] = profile;
    call.c->gpr[4] = e.c;
    call.c->gpr[5] = pos;
    call.c->gpr[6] = 0;
    call.c->gpr[7] = 0;
    const bool was = g.applyingRemote;
    g.applyingRemote = true;
    const uint32_t made = call.Run(kFnConstruct);
    g.applyingRemote = was;
    if (!InRam(made)) return;
    g.thrown[Memory::Read32(made)] = number;
    Game::Throw t{Memory::Read32(made), e.c, profile, 0, 0, 0, 0, g.seq};
    std::memcpy(&t.x, &e.d, 4);
    std::memcpy(&t.y, &e.e, 4);
    std::memcpy(&t.vx, &e.f, 4);
    std::memcpy(&t.vy, &e.g, 4);
    g.throwsToSet.push_back(t);
    if (g.shotLogs++ < 60) OLOG("online: Bowser throws %u (%08X) as in player %d's game, at %.1f,%.1f\n", profile, e.c, e.slot + 1, t.vx, t.vy);
}

// A rock that hits a player breaks (its own hit callbacks, 0x80E34E70..0x80E352F0: a player, a Yoshi, a star; some kinds only): in every game, as there is but one
// of it. Only the game of the player it hit knows.
void ThrowBroke(uint32_t rock) {
    if (!g.active || !g.inCourse || g.coop || g.offline || g.tearingDown || g.applyingRemote || g.localSlot < 0) return;
    auto it = g.thrown.find(Memory::Read32(rock));
    if (it == g.thrown.end()) return;
    const uint32_t number = it->second;
    g.thrown.erase(it);
    if (!g.throwsBroken.insert(number).second) return;
    Event e;
    e.type = kEvShot;   // live only
    e.course = g.course;
    e.a = static_cast<uint32_t>(g.area) << 24 | (number & 0xFFFFFF);
    e.b = kBowserBrokeTag | Profile(rock);
    e.c = number >> 24;
    OnlineClient::SendEvent(e);
    if (g.shotLogs++ < 60) OLOG("online: Bowser's rock %08X broke on us: told\n", number);
}
void ApplyBroke(const Event& e) {
    if (g.tearingDown || g.coop || !g.inCourse || e.course != g.course || (e.a >> 24) != g.area) return;
    const uint32_t number = (e.c & 0xFF) << 24 | (e.a & 0xFFFFFF);
    if (!g.throwsBroken.insert(number).second) return;
    for (auto it = g.thrown.begin(); it != g.thrown.end(); ++it) {
        if (it->second != number) continue;
        GuestCall find;
        find.c->gpr[3] = it->first;
        const uint32_t rock = find.Run(kFnSearchBaseById);
        g.thrown.erase(it);
        if (!InRam(rock)) return;
        for (int i = 0; i < 2; ++i) {   // its own two puffs (its sound comes with the other sounds of that game)
            GuestCall puff;
            const uint32_t none = puff.Scratch(0);
            Memory::Write32(none, 0);
            Memory::Write16(none + 4, 0);
            puff.c->gpr[3] = i == 0 ? 0x80E59140u : 0x80E59150u;
            puff.c->gpr[4] = 0;
            puff.c->gpr[5] = rock + kActPos;
            puff.c->gpr[6] = none;
            puff.c->gpr[7] = i == 0 ? 0x80E54018u : 0x80E54024u;
            puff.Run(0x8016C890u);   // mEf::createEffect
        }
        const bool was = g.applyingRemote;
        g.applyingRemote = true;
        GuestCall gone;
        gone.c->gpr[3] = rock;
        gone.c->gpr[4] = 1;
        gone.Run(kFnDeleteActor);
        g.applyingRemote = was;
        if (g.shotLogs++ < 60) OLOG("online: Bowser's rock %08X broke on player %d: here too\n", number, e.slot + 1);
        return;
    }
}

// A meteor of Bowser's Keep, shot: it bursts, and lets out what is in it. Counted in the game of the player who shot it
// (another's shot, as seen here, leaves it alone); the others then burst theirs, in the game's own way.
void MeteorShot(uint32_t meteor, uint32_t shot) {
    if (!g.active || !g.inCourse || g.coop || g.offline || g.tearingDown || g.localSlot < 0) return;
    auto k = g.flagToKey.find(Memory::Read32(meteor + kActSpawnFlag));
    if (k == g.flagToKey.end()) return;
    g.meteorKey = k->second;
    g.meteorAt = g.seq;
    if (g.meteorKind > 0) Memory::Write32(meteor + 4, (Memory::Read32(meteor + 4) & ~0x03000000u) | (static_cast<uint32_t>(g.meteorKind & 3) << 24));
    if (!g.meteorsBurst.insert(k->second).second) return;   // (met more than once before it is gone)
    if (g.applyingRemote) return;                           // (shot in another game: ApplyMeteor)
    for (auto it = g.bursts.begin(); it != g.bursts.end(); ++it) {
        if (it->id != Memory::Read32(shot)) continue;
        OLOG("online: meteor %012llX bursts here too\n", static_cast<unsigned long long>(k->second));
        g.bursts.erase(it);   // (shot in another game: the shot ApplyMeteor put there)
        return;
    }
    Event e;
    e.type = kEvShot;   // live only
    e.course = g.course;
    e.a = static_cast<uint32_t>(g.area) << 24;
    e.b = kMeteorTag;
    e.c = static_cast<uint32_t>(k->second >> 32);
    e.d = static_cast<uint32_t>(k->second);
    e.e = Memory::Read32(meteor + kActPos);
    e.f = Memory::Read32(meteor + kActPos + 4);
    OnlineClient::SendEvent(e);
    if (g.shotLogs++ < 60) OLOG("online: meteor %012llX (%u) shot by us: told\n", static_cast<unsigned long long>(k->second), (Memory::Read32(meteor + 4) >> 24) & 3);
}
void ApplyMeteor(const Event& e) {
    if (g.tearingDown || g.coop || !g.inCourse || e.course != g.course || (e.a >> 24) != g.area) return;
    const uint64_t key = (static_cast<uint64_t>(e.c) << 32) | e.d;
    auto f = g.keyToFlag.find(key);
    auto a = f == g.keyToFlag.end() ? g.flagToActor.end() : g.flagToActor.find(f->second);
    if (a == g.flagToActor.end() || !InRam(a->second) || Memory::Read32(a->second + kActSpawnFlag) != a->first ||
        Profile(a->second) != kProfileMeteor || Memory::Read8(a->second + 11) != 0) {
        g.killed.insert(key);   // (not here yet, or shot here as well)
        return;
    }
    // A shot put on it, to meet it as any other does (its hit callback, 0x80E3CECC, run from here let out four bubbles).
    const uint32_t meteor = a->second;
    GuestCall call;
    const uint32_t pos = call.Scratch(0);
    for (uint32_t i = 0; i < 3; ++i) Memory::Write32(pos + 4 * i, Memory::Read32(meteor + kActPos + 4 * i));
    call.c->gpr[3] = kProfileCarShot;
    call.c->gpr[4] = 0;
    call.c->gpr[5] = pos;
    call.c->gpr[6] = 0;
    call.c->gpr[7] = 0;
    const bool was = g.applyingRemote;
    g.applyingRemote = true;
    const uint32_t shot = call.Run(kFnConstruct);
    g.applyingRemote = was;
    if (InRam(shot) && g.meteorsBurst.count(key) == 0) g.bursts.push_back({Memory::Read32(shot), meteor, key, g.seq});
    if (g.shotLogs++ < 60) OLOG("online: meteor %012llX shot by player %d\n", static_cast<unsigned long long>(key), e.slot + 1);
}
// The shots put on meteors stay on them till they meet.
void BurstTick() {
    for (auto it = g.bursts.begin(); it != g.bursts.end();) {
        GuestCall find;
        find.c->gpr[3] = it->id;
        const uint32_t shot = find.Run(kFnSearchBaseById);
        auto f = g.keyToFlag.find(it->key);
        auto a = f == g.keyToFlag.end() ? g.flagToActor.end() : g.flagToActor.find(f->second);
        const bool there = a != g.flagToActor.end() && a->second == it->meteor && InRam(it->meteor);
        if (!InRam(shot) || !there || g.seq - it->at > 20) {
            OLOG("online: meteor %012llX: the shot put on it met nothing (%s)\n", static_cast<unsigned long long>(it->key), !InRam(shot) ? "it went" : there ? "too long" : "the meteor went");
            if (InRam(shot)) {
                GuestCall gone;
                gone.c->gpr[3] = shot;
                gone.c->gpr[4] = 1;
                gone.Run(kFnDeleteActor);
            }
            it = g.bursts.erase(it);
            continue;
        }
        for (uint32_t i = 0; i < 2; ++i) {
            Memory::Write32(shot + kActPos + 4 * i, Memory::Read32(it->meteor + kActPos + 4 * i));
            Memory::WriteFloat32(shot + kActSpeed + 4 * i, 0.0f);
        }
        ++it;
    }
}

// Testing (trace=72): the switches, the events and Bowser of the bridge fight, whenever one of them changes.
void TraceBridge() {
    static std::string last;
    std::string line;
    char part[200];
    const uint32_t mng = Memory::Read32(kSwitchInstance);
    std::snprintf(part, sizeof part, "ev %016llX", InRam(mng) ? static_cast<unsigned long long>(ReadFlags(mng)) : 0ull);
    line = part;
    std::map<uint32_t, uint32_t> sorted(g.flagToActor.begin(), g.flagToActor.end());
    for (const auto& [flag, actor] : sorted) {
        if (!InRam(actor) || Memory::Read32(actor + kActSpawnFlag) != flag) continue;
        const uint16_t p = Profile(actor);
        if (p != 72 && p != 257 && p != 431) continue;
        std::string state = StateName(EnemyState(actor));
        if (const size_t at = state.find("StateID_"); at != std::string::npos) state = state.substr(at + 8);
        const HitCounter* c = CounterOf(actor);
        const uint32_t at = c != nullptr ? CounterAt(actor, *c) : 0;
        if (p == 431) std::snprintf(part, sizeof part, " | L%.0f:%u%s", RdF(actor + kActPos), Memory::Read8(actor + 292), Memory::Read8(actor + kEnDead) ? "x" : "");
        else std::snprintf(part, sizeof part, " | %s%.0f/%X %s v%u hp%d", p == 72 ? "S" : "B", p == 72 ? RdF(actor + kActPos) : 0.0f, flag & 0xFFF, state.c_str(),
                      Memory::Read8(actor + 292), at != 0 ? ReadCounter(at, *c) : -99);
        line += part;
    }
    if (line == last) return;
    last = line;
    OLOG("online: bridge %u t%lld %s\n", g.courseFrames, WallMs(), line.c_str());
}

void DamageTick(const OnlineClient::View& view) {
    if (g.traceProfile == 72) TraceBridge();
    ThrowTick();
    BurstTick();
    BeatBosses();
    for (const auto& [flag, actor] : g.flagToActor) {
        const HitCounter* c = CounterOf(actor);
        if (c == nullptr || Memory::Read32(actor + kActSpawnFlag) != flag) continue;
        const uint32_t at = CounterAt(actor, *c);
        auto k = g.flagToKey.find(flag);
        if (at == 0 || k == g.flagToKey.end() || g.killed.count(k->second) != 0 || Memory::Read8(actor + kEnDead) != 0) continue;
        const uint64_t key = k->second;
        if (g.join.inFinal && Memory::Read32(actor + 0x60) == kCaptainBowserVt) {
            // (Beaten there before we were in: he only waits here to go. Our shots must not begin his end over again.)
            if (BowserEnd(actor, EnemyState(actor)) == 0) WriteCounter(at, *c, 10000);
            continue;
        }
        const int32_t now = ReadCounter(at, *c);
        auto [it, first] = g.hits.try_emplace(actor, Game::HitsSeen{now, now, g.seq});
        Game::HitsSeen& seen = it->second;
        if (first) continue;
        if (IsBoss(actor) && !BossSettled(actor)) {   // (still being set up)
            seen.last = seen.least = now;
            continue;
        }
        const int32_t hit = c->dir * (now - seen.last);
        if (c->dir * (now - seen.least) < 0) seen.least = now;
        if (Memory::Read32(actor + 0x60) == kBridgeBowserVt) {
            // Bowser on his bridge: each game has every switch pressed (PressBridgeSwitch), and hurts him by it itself.
            // Only how far he is gets told: a game that has missed one for good is put as far as the others.
            Game::BridgeTold& told = g.bridgeTold;
            if (hit < 0) told.over = true;   // (falling: his count is set anew)
            if (hit > 0) {
                TellHits(key, now, 0);
                seen.toldAt = g.seq;
                OLOG("online: %s %012llX hit here: %d -> %d, told\n", c->name, static_cast<unsigned long long>(key), seen.last, now);
            } else if (!told.over && g.othersHere && now < seen.least && g.seq - seen.toldAt >= 60) {
                seen.toldAt = g.seq;
                TellHits(key, now, 0);
            }
            seen.last = now;
            if (!told.known || told.over || now <= told.value) {
                told.since = 0;
            } else if (told.since == 0) {
                told.since = std::max(1u, g.seq);
            } else if (g.seq - told.since > 240) {
                OLOG("online: %s %012llX: a hit missed here: %d -> %d, as in the others' games\n", c->name, static_cast<unsigned long long>(key), now, told.value);
                WriteCounter(at, *c, told.value);
                seen.last = told.value;
                told.since = 0;
            }
            continue;
        }
        auto own = g.entityOwner.find(key);
        const int owner = own != g.entityOwner.end() && own->second >= 0
                              ? own->second : EntityOwner(key, RdF(actor + kActPos), RdF(actor + kActPos + 4), view);
        const bool runs = owner == view.localSlot;
        if (hit > 0) {
            auto touch = g.localTouch.find(actor);
            auto shot = g.shotHits.find(actor);
            const bool shotNow = shot != g.shotHits.end() && g.seq - shot->second.at <= 3;
            const bool byUs = (touch != g.localTouch.end() && g.seq - touch->second <= 10) || (shotNow && !shot->second.shown);
            const bool theirs = !byUs && (shotNow ? shot->second.shown : !runs);
            const bool alive = c->dir * (c->last - now) >= 0;
            if (theirs && g.othersHere) {
                if (alive) {   // (beaten by it: that goes its way)
                    WriteCounter(at, *c, seen.last);
                    if (g.hitLogs++ < 200) {
                        OLOG("online: %s %012llX: a hit here that is another game's to count (%d, not %d)\n", c->name,
                             static_cast<unsigned long long>(key), seen.last, now);
                    }
                    continue;
                }
            } else if (alive) {
                const bool solid = !shotNow && IsBoss(actor);
                if (solid) g.solidAt[actor] = g.seq;
                TellHits(key, now, hit, solid);
                seen.toldAt = g.seq;
                if (g.hitLogs++ < 200) {
                    OLOG("online: %s %012llX hit here: %d -> %d, told\n", c->name, static_cast<unsigned long long>(key), seen.last, now);
                }
            }
        }
        seen.last = now;
        if (runs && g.othersHere && c->dir * (now - seen.least) > 0 && c->dir * (c->last - now) >= 0 && g.seq - seen.toldAt >= 60) {
            seen.toldAt = g.seq;
            TellHits(key, now, 0);
        }
    }
}

// Captain Bowser hurt in another player's game: as his own hit callback (0x80E31F04) goes on after taking the life off:
// a roar at half of it, his end below nothing, else a flinch.
void BowserReacts(uint32_t actor, int32_t life) {
    if (BossInDefeat(actor)) return;
    GuestCall call;
    call.c->gpr[3] = actor;
    if (life < 0) {
        call.Run(0x80E33A60u);
        return;
    }
    const uint32_t change = Memory::Read32(Memory::Read32(actor + 0x60) + 212);
    if (!InRam(change)) return;
    call.c->gpr[4] = life == static_cast<int32_t>(Memory::Read32(actor + 5872)) / 2 ? 0x80E6943Cu : 0x80E6947Cu;   // Roar, Damage
    call.Run(change);
}

void ApplyHits(const Event& e) {
    if (!g.inCourse || g.coop || g.tearingDown || e.course != g.course || (e.a >> 24) != g.area) return;
    const uint64_t key = (static_cast<uint64_t>(e.c) << 32) | e.d;
    auto f = g.keyToFlag.find(key);
    auto a = f == g.keyToFlag.end() ? g.flagToActor.end() : g.flagToActor.find(f->second);
    if (a == g.flagToActor.end() || !InRam(a->second) || Memory::Read32(a->second + kActSpawnFlag) != a->first) return;
    const uint32_t actor = a->second;
    const HitCounter* c = CounterOf(actor);
    const uint32_t at = c != nullptr ? CounterAt(actor, *c) : 0;
    if (at == 0 || g.killed.count(key) != 0 || Memory::Read8(actor + kEnDead) != 0) return;
    if (IsBoss(actor) && !BossSettled(actor)) return;   // (its intro first; said again soon)
    if (g.join.inFinal && Memory::Read32(actor + 0x60) == kCaptainBowserVt) return;   // (DamageTick)
    const int32_t now = ReadCounter(at, *c);
    if (c->dir * (c->last - now) < 0) return;           // beaten here already
    const int32_t value = static_cast<int32_t>(e.e);
    if (Memory::Read32(actor + 0x60) == kBridgeBowserVt) {   // (DamageTick)
        if (!g.bridgeTold.known || value < g.bridgeTold.value) g.bridgeTold.value = value;
        g.bridgeTold.known = true;
        return;
    }
    int32_t hit = std::clamp(static_cast<int32_t>(e.f), 0, 100);
    if ((e.b & 1u) != 0) {
        // A boss landed on: it cannot be hurt again at once, by anyone. Both at the same moment (each before
        // hearing of the other's): one hit, in both games.
        auto ours = g.solidAt.find(actor);
        if (ours != g.solidAt.end() && g.seq - ours->second < kBossSafe) {
            hit = 0;
            if (g.hitLogs++ < 200) {
                OLOG("online: %s %012llX hit by player %d and us at once: one hit\n", c->name, static_cast<unsigned long long>(key), e.slot + 1);
            }
        }
        g.safeTill[actor] = g.seq + kBossSafe;
    }
    int32_t next = now + c->dir * hit;
    if (c->dir * (value - next) > 0) next = value;      // (hits from before our copy was made)
    if (c->dir * (next - c->last) > 0) next = c->last;
    if (c->dir * (next - now) <= 0) return;
    // (A hit of our own not looked at yet, this same frame, stays one: only what was taken on now is counted as seen.)
    auto seen = g.hits.try_emplace(actor, Game::HitsSeen{now, now, g.seq}).first;
    seen->second.last += next - now;
    WriteCounter(at, *c, next);
    if (hit > 0 && Memory::Read32(actor + 0x60) == kCaptainBowserVt) BowserReacts(actor, next);
    if (g.hitLogs++ < 200) {
        OLOG("online: %s %012llX hit in player %d's game: %d -> %d here\n", c->name, static_cast<unsigned long long>(key),
             e.slot + 1, now, next);
    }
}

// ---- A boss's intro, for one who comes in late ----
// Each game plays the intro as its own player sets it off. If another player's is over, or further on, ours is
// run on, unseen and unheard, till it is over or as far as theirs: the whole game goes on several frames in one
// (everything but the drawing), so that all it sets up is set up. (Cut short instead, the boss music started
// while the course's was still stopping, and crashed: music started right after such a run waits for that.)
// How far ours is: 0 none (or not set off yet), 1 running, 2 over.
int IntroNow(uint16_t& id) {
    static std::unordered_map<uint32_t, int> known;   // the director's states
    const uint32_t mgr = Memory::Read32(0x8042F680u - 22848u);
    const uint32_t dir = InRam(mgr) ? Memory::Read32(mgr + 24) : 0;
    if (InRam(dir) && InRam(Memory::Read32(dir + 0x60))) {   // the game's own bosses: daBossDemo_c runs intro and fight
        GuestCall find;
        find.c->gpr[3] = Memory::Read32(dir);
        if (find.Run(0x80162D00u) == dir) {
            id = Profile(dir);
            const uint32_t state = EnemyState(dir);
            auto it = known.find(state);
            if (it == known.end()) {
                const std::string name = StateName(state);
                int phase = name.find("::StateID_") == std::string::npos ? 0 : 1;
                if (name.find("Ready") != std::string::npos) phase = 0;
                if (name.find("BattleIn") != std::string::npos || name.find("BattleEd") != std::string::npos) phase = 2;
                it = known.emplace(state, phase).first;
                OLOG("online: boss director %u: %s (%s)\n", id, name.c_str(),
                     phase == 0 ? "not begun" : phase == 1 ? "the intro" : "the fight");
            }
            if (it->second != 0) return it->second;   // (1-Tower has one that never begins, beside Newer's own boss)
        }
    }
    static std::unordered_map<uint32_t, bool> grows;   // Newer's: the boss's own first state
    int phase = 0;
    for (const auto& [actor, first] : g.bossSince) {
        if (!InRam(actor)) continue;
        auto a = g.flagToActor.find(Memory::Read32(actor + kActSpawnFlag));
        if (a == g.flagToActor.end() || a->second != actor) continue;
        const uint32_t state = EnemyState(actor);
        auto it = grows.find(state);
        if (it == grows.end()) {
            const std::string name = StateName(state);
            it = grows.emplace(state, name.find("::StateID_Grow") != std::string::npos || name.find("::StateID_Intro") != std::string::npos).first;
        }
        if (it->second) { id = Profile(actor); return 1; }
        if (g.bossSettled.count(actor) != 0) { id = Profile(actor); phase = 2; }
    }
    return phase;
}

// Another player in this room is past the boss's intro: the fight is on.
bool TheirFightOn() {
    OnlineClient::View view;
    OnlineClient::GetView(view);
    for (int i = 0; i < kMaxPlayers; ++i) {
        const Game::TheirIntro& t = g.theirIntro[i];
        const OnlineClient::PeerView& p = view.peers[i];
        if (i == view.localSlot || t.phase != 2 || t.course != g.course || t.area != g.area || g.seq - t.at > 240) continue;
        if (!p.connected || p.samples == 0) continue;
        const PlayerState& st = p.recent[0].state;
        if (st.course == g.course && st.area == g.area) return true;
    }
    return false;
}
// Coming into a boss fight others are already in: not to be hurt for three seconds, from when our player can move
// (and again from the end of the intro, if that was still to come). Those who came in together, a moment apart by
// their pings, are not coming into it.
constexpr uint32_t kFightShield = 180, kFightJoinAfter = 45;
void FightShieldTick(int phase) {
    if (g.fightShield == 3) return;
    if (g.fightShield == 0) {
        if (phase == 2) { g.fightShield = 3; return; }   // our own fight, from its start
        g.fightOnFor = TheirFightOn() ? g.fightOnFor + 1 : 0;
        if (g.fightOnFor < kFightJoinAfter) return;
        g.fightShield = 1;
        OLOG("online: coming into a boss fight that is on\n");
    }
    if (phase == 1 || g.localDead || !InRam(g.localPlayer) || (Memory::Read32(kPlayersInDemo) & 1u) != 0) return;
    if (g.fightShield == 2 && phase != 2) return;
    if (Memory::Read32(g.localPlayer + kPyNoDamage) < kFightShield) Memory::Write32(g.localPlayer + kPyNoDamage, kFightShield);
    g.fightShield = phase == 2 ? 3 : 2;
    OLOG("online: in the boss fight: not to be hurt for %u frames\n", kFightShield);
}

// After every frame of the game, those run ahead too.
void IntroTick() {
    uint16_t id = 0;
    const int phase = IntroNow(id);
    if (phase == 1) {
        if (g.introPhase != 1) {
            g.introFrames = g.aheadFrames = g.aheadSince = g.aheadMark = 0;
            g.aheadStuck = false;
            OLOG("online: boss %u: its intro begins\n", id);
        }
        ++g.introFrames;
    } else if (phase == 2 && g.introPhase == 1) {
        OLOG("online: boss %u: its intro is over after %u frames (%u of them run ahead)\n", id, g.introFrames, g.aheadFrames);
    }
    g.introPhase = phase;
    if (phase != 0) g.introId = id;
    FightShieldTick(phase);
}

void TellIntro() {
    g.introTold = g.introPhase;
    g.introToldAt = g.seq;
    Event e;
    e.type = kEvShot;   // live only (the server passes it on as one)
    e.course = g.course;
    e.a = static_cast<uint32_t>(g.area) << 24;
    e.b = kIntroTag | static_cast<uint32_t>(g.introPhase);
    e.c = g.introFrames;
    e.d = g.introId;
    OnlineClient::SendEvent(e);
}
void IntroTell() {
    if (g.introPhase == 0 && g.introTold == 0) return;
    const uint32_t every = 30;   // (one coming in must know soon)
    if (g.introPhase == g.introTold && (g.introPhase == 0 || g.seq - g.introToldAt < every)) return;
    TellIntro();
}
void ApplyIntro(const Event& e) {
    if (e.slot >= kMaxPlayers || static_cast<int>(e.slot) == g.localSlot) return;
    Game::TheirIntro& t = g.theirIntro[e.slot];
    t.course = e.course;
    t.area = static_cast<uint8_t>(e.a >> 24);
    t.phase = static_cast<int>(e.b & 0xFF);
    t.frames = e.c;
    t.id = static_cast<uint16_t>(e.d);
    t.at = g.seq;
}

// How far our intro should be: as far as the furthest player's in this room (0: nobody's; ~0: theirs is over).
uint32_t IntroTarget() {
    OnlineClient::View view;
    OnlineClient::GetView(view);
    uint32_t target = 0;
    for (int i = 0; i < kMaxPlayers; ++i) {
        const Game::TheirIntro& t = g.theirIntro[i];
        const OnlineClient::PeerView& p = view.peers[i];
        if (i == view.localSlot || t.phase == 0 || t.course != g.course || t.area != g.area || t.id != g.introId || g.seq - t.at > 240) continue;
        if (!p.connected || p.samples == 0) continue;
        const PlayerState& st = p.recent[0].state;
        if (st.course != g.course || st.area != g.area) continue;   // (they have left it)
        target = std::max(target, t.phase == 2 ? 0xFFFFFFFFu : t.frames + (g.seq - t.at));
    }
    return target;
}

extern "C" void func_80162E10(CpuContext* ctx);   // fManager_c::mainLoop: one frame of everything there is
extern "C" void func_800B0B00(CpuContext* ctx);   // dFader_c::calc: the screen's fade, a frame on (after the main loop)
// Something that changes as the intro goes from step to step (the director's or the boss's state, and its step in it).
uint32_t IntroMark() {
    const uint32_t mgr = Memory::Read32(0x8042F680u - 22848u);
    const uint32_t dir = InRam(mgr) ? Memory::Read32(mgr + 24) : 0;
    if (InRam(dir) && Profile(dir) == g.introId) return EnemyState(dir) * 31u + Memory::Read32(dir + 864);
    return g.introFrames;   // (Newer's count their frames)
}
void RunAhead(CpuContext* ctx, uint32_t target) {
    constexpr uint32_t kMostAhead = 2400;             // longer than any intro: then it plays on as it is
    constexpr auto kBudget = std::chrono::milliseconds(11);
    const auto start = std::chrono::steady_clock::now();
    const uint32_t stopAt = ctx->gpr[13] - 21200;     // which of its lists it leaves out: 16 the drawing
    static CpuContext kept;                           // (one game thread, never within itself)
    kept = *ctx;
    const uint32_t timer = Memory::Read32(kStageTimerPtr);
    const uint32_t time = InRam(timer) ? Memory::Read32(timer + 4) : 0, stage = Memory::Read32(kStageFrames);
    if (g.aheadFrames == 0) {
        OLOG("online: a boss's intro at frame %u, another player's %s: ours is run on\n", g.introFrames,
             target == 0xFFFFFFFFu ? "is over" : ("at " + std::to_string(target)).c_str());
    }
    g.aheadRun = true;
    while (g.introPhase == 1 && g.introFrames < target && g.aheadFrames < kMostAhead && !WaitsForSeat()) {
        const uint32_t stop = Memory::Read32(stopAt);
        Memory::Write32(stopAt, stop | 16u);
        func_80162E10(ctx);
        Memory::Write32(stopAt, (Memory::Read32(stopAt) & ~16u) | (stop & 16u));
        *ctx = kept;
        func_800B0B00(ctx);   // (coming in, the player waits for the screen to have opened, and the intro for the player)
        *ctx = kept;
        ++g.aheadFrames;
        if (g.traceProfile == 8 && g.join.car && g.aheadFrames < 400 && g.aheadFrames % 4 == 0) {   // testing: coming in by our car
            const uint32_t me = g.localPlayer, car = CarOf(0), bg = Memory::Read32(kBgParameter);
            OLOG("online: ahead %u course %u us %.0f,%.0f demo %08X stops %02X %02X state %s car %.0f,%.0f rider %d seen %u screen %.0f\n", g.aheadFrames, g.courseFrames,
                 RdF(me + kActPos), RdF(me + kActPos + 4), Memory::Read32(kPlayersInDemo), Memory::Read8(kSceneStopNow), Memory::Read8(kSceneStopNext),
                 StateName(Memory::Read32(me + kPyStateNow)).c_str(), car ? RdF(car + kActPos) : 0.0f, car ? RdF(car + kActPos + 4) : 0.0f,
                 car ? (Memory::Read32(car + kCarRider) == me ? 1 : 0) : -1, car ? Memory::Read8(car + 292) : 0, InRam(bg) ? RdF(bg + 0x38) : 0.0f);
        }
        IntroTick();
        const uint32_t mark = IntroMark();
        if (mark != g.aheadMark) {
            g.aheadMark = mark;
            g.aheadSince = g.aheadFrames;
        } else if (g.aheadFrames - g.aheadSince > 420) {
            g.aheadStuck = true;
            OLOG("online: the intro does not go on (frame %u, step %u; our player: %s): it plays on by itself\n", g.introFrames,
                 mark, StateName(Memory::Read32(g.localPlayer + kPyStateNow)).c_str());
            break;
        }
        if (std::chrono::steady_clock::now() - start >= kBudget) break;
    }
    g.aheadRun = false;
    g.aheadAt = std::max(1u, g.seq);
    g.aheadCover = 1.0f;
    // The course's time and its frame count are the room's: not run on with it.
    if (InRam(timer) && Memory::Read32(kStageTimerPtr) == timer) Memory::Write32(timer + 4, time);
    Memory::Write32(kStageFrames, stage);
}

constexpr uint32_t kMusicStopFrames = 90;   // the course's music has faded out by then
extern "C" void Online_MainLoop(CpuContext* ctx) {
    const bool on = g.active && g.inCourse && !g.coop && !g.offline && !g.tearingDown && InRam(g.localPlayer);
    if (!on) { func_80162E10(ctx); return; }
    if (g.aheadCover > 0.0f) g.aheadCover = std::max(0.0f, g.aheadCover - 0.06f);
    if (g.heldMusic != 0 && g.seq - g.musicStopAt >= kMusicStopFrames) {
        static CpuContext kept;
        kept = *ctx;
        const uint32_t what = g.heldMusic;
        g.heldMusic = 0;
        OLOG("online: the music held back (%u) starts now\n", what);
        GuestCall music;
        music.c->gpr[3] = Memory::Read32(kSndSceneMgr);
        music.c->gpr[4] = what;
        music.Run(0x8019BC50u);
        *ctx = kept;
    }
    if (g.aheadStuck && IntroMark() != g.aheadMark) {   // it has got past that: on again
        g.aheadStuck = false;
        g.aheadSince = g.aheadFrames;
    }
    if (g.introPhase == 1 && !g.localDead && !g.aheadStuck && g.aheadFrames < 2400) {
        const uint32_t target = IntroTarget();
        if (target > g.introFrames + 8 && !WaitsForSeat()) RunAhead(ctx, target);
    }
    func_80162E10(ctx);
    if (g.inCourse && !g.tearingDown) IntroTick();
}
REGISTER_NATIVE_FUNCTION_AS(0x80162E10, Online_MainLoop, "Online_MainLoop_80162e10");

// SndSceneMgr: a music of the course's on (r4: which), and off again.
extern "C" void func_8019BC50(CpuContext* ctx);
extern "C" void Online_MusicOn(CpuContext* ctx) {
    if (g.active && g.inCourse && g.aheadAt != 0 && g.seq - g.aheadAt < kMusicStopFrames && g.musicStopAt != 0 &&
        g.seq - g.musicStopAt < kMusicStopFrames) {
        g.heldMusic = ctx->gpr[4];
        OLOG("online: music %u waits for the course's to have stopped (%u frames ago)\n", ctx->gpr[4], g.seq - g.musicStopAt);
        return;
    }
    func_8019BC50(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x8019BC50, Online_MusicOn, "Online_MusicOn_8019bc50");
extern "C" void func_8019BD20(CpuContext* ctx);
extern "C" void Online_MusicOff(CpuContext* ctx) {
    g.musicStopAt = std::max(1u, g.seq);
    if (g.heldMusic == ctx->gpr[4]) g.heldMusic = 0;
    func_8019BD20(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x8019BD20, Online_MusicOff, "Online_MusicOff_8019bd20");

void OnFrameWork();

// Testing (NSMBW_TEST_PSWMUSIC=1, or 2 without the registers kept): the P switch's music started from here,
// ten seconds into the title's course.
void TestPSwitchMusic(int mode) {
    static uint32_t frames = 0;
    if (mode == 0 || Memory::Read32(kSceneWord) % 0x10000u != kSceneStage) return;
    if (++frames != 600 || !InMem(Memory::Read32(kSndSceneMgr))) return;
    OLOG("online: test: the P switch's music from the frame's work (registers %s)\n", mode == 2 ? "not kept" : "kept");
    GuestCall music;
    music.c->gpr[3] = Memory::Read32(kSndSceneMgr);
    music.c->gpr[4] = 8;
    music.Run(kFnPSwMusic);
}

// Run in the middle of the game's own code (as it reads the first remote): that code's registers are kept
// round it. A call into the game made here has registers of its own, but one that waits for another of the
// game's threads (the P switch's music, opening its file) comes back with them loaded over the game's: it went
// on with a wrong stack and crashed the same frame (another player's P switch, not pressed here).
void OnFrame() {
    static const int test = [] {
        const char* v = std::getenv("NSMBW_TEST_PSWMUSIC");
        return v != nullptr ? std::atoi(v) : 0;
    }();
    CpuContext* const game = TryGetCpuContext();
    if (game == nullptr) { OnFrameWork(); return; }
    static CpuContext kept;   // (one game thread, never within itself)
    kept = *game;
    OnFrameWork();
    TestPSwitchMusic(test);
    if (test == 2) return;
    if (game->gpr[1] != kept.gpr[1]) {
        static uint32_t logs = 0;
        if (logs++ < 30) {
            OLOG("online: the game's registers were changed under it (stack %08X, was %08X): put back\n", game->gpr[1], kept.gpr[1]);
        }
    }
    *game = kept;
}

// For the log: our player, or another, somewhere else from one frame to the next, and what might have done it.
void WatchJumps(const OnlineClient::View& view) {
    static struct { uint32_t frame = 0, seq = 0; float x = 0, y = 0; } was[kMaxPlayers + 1];
    static int logs = 0;
    const auto see = [&](int i, uint32_t seq, float x, float y) {
        auto& w = was[i];
        const float dx = x - w.x, dy = y - w.y;
        const uint32_t gap = g.seq - w.frame;
        const bool jump = w.seq != 0 && gap <= 30 && std::hypot(dx, dy) > 64.0f + 12.0f * static_cast<float>(gap);
        w = {g.seq, seq, x, y};
        return jump && logs < 60 ? (++logs, true) : false;
    };
    if (InRam(g.localPlayer) && g.courseFrames > 60) {
        const uint32_t me = g.localPlayer, bg = Memory::Read32(kBgParameter);
        const float ox = was[kMaxPlayers].x, oy = was[kMaxPlayers].y;
        if (see(kMaxPlayers, 1, RdF(me + kActPos), RdF(me + kActPos + 4))) {
            OLOG("online: JUMP: we went from %.0f,%.0f to %.0f,%.0f (frame %u, state %s, dead %d, on platform %012llX, carried by %d, eaten %d, "
                 "joining %d, demo %08X, screen %.0f)\n", ox, oy, RdF(me + kActPos), RdF(me + kActPos + 4), g.courseFrames,
                 StateName(Memory::Read32(me + kPyStateNow)).c_str(), g.localDead ? 1 : 0, static_cast<unsigned long long>(g.ourStep), g.carriedBy,
                 g.eatenBy != 0 ? 1 : 0, g.join.following ? 1 : 0, Memory::Read32(kPlayersInDemo), InRam(bg) ? RdF(bg + 0x38) : 0.0f);
        }
    } else {
        was[kMaxPlayers].seq = 0;
    }
    for (int i = 0; i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& p = view.peers[i];
        if (i == view.localSlot || !p.connected || p.samples == 0 || p.recent[0].state.course != g.course || p.recent[0].state.area != g.area ||
            (p.recent[0].state.flags & kPsDead) != 0) { was[i].seq = 0; continue; }
        const PlayerState& s = p.recent[0].state;
        if (s.seq == was[i].seq) continue;
        const float ox = was[i].x, oy = was[i].y;
        if (see(i, s.seq, s.pos[0], s.pos[1])) {
            OLOG("online: JUMP: player %d went from %.0f,%.0f to %.0f,%.0f in their game (flags %02X, anim %u)\n", i + 1, ox, oy, s.pos[0], s.pos[1],
                 s.flags, s.anim);
        }
    }
}

void OnFrameWork() {
    ForceTitleDemo();
    if (!g.active) return;
    if (g.traceProfile != 0) ::OnlineWatchdog::Tick();   // testing: a stack in the log when the frames stop
    ++g.seq;
    const uint16_t scene = Memory::Read16(kNowScene);
    if (scene == kSceneCourseIn) {
        g.viaCourseIn = true;
    } else if (scene != kSceneStage) {
        g.viaCourseIn = false;
    }
    if (scene != kSceneStage && g.inCourse) {
        g.inCourse = false;
        for (Puppet& p : g.puppets) p = Puppet();
        RestorePlayerTypes();
    }
    if (g.inCourse) { ++g.courseFrames; ++g.entryFrames; }
    g.localPlayer = g.inCourse ? GetPlayer(0) : 0;

    OnlineClient::View view;
    OnlineClient::GetView(view);
    g.localSlot = view.localSlot;
    AssignPuppets(view);

    // Tiles changed in this area before we got here (or before it was loaded again).
    // (Again a few times: the course may still have been loading, and put its own tiles over them.)
    if (g.inCourse && !g.tearingDown && (g.courseFrames == 2 || g.courseFrames == 10 || g.courseFrames == 30 || g.courseFrames == 90)) {
        int put = 0;
        for (const auto& [key, e] : g.tiles) {
            if ((e.a >> 24) != g.area) continue;
            if (g.courseFrames != 2) {
                if (((e.a >> 16) & 0xFF) != 0) continue;
                GuestCall unit;
                unit.c->gpr[3] = Memory::Read32(unit.c->gpr[13] - 22704);
                unit.c->gpr[4] = e.b >> 16;
                unit.c->gpr[5] = e.b & 0xFFFF;
                unit.c->gpr[6] = 0;
                if (!InMem(unit.c->gpr[3]) || (unit.Run(kFnGetMaskedUnit) & 0xFFFF) == (e.c & 0xFFFF)) continue;
            }
            ApplyTile(e);
            ++put;
        }
        if (put != 0 && g.courseFrames != 2) OLOG("online: %d tiles of the course as it is now put again at frame %u\n", put, g.courseFrames);
    }
    Event e;
    while (OnlineClient::PopEvent(e)) OnEvent(e);
    if (g.testChar >= 0 && !g.inCourse) Memory::Write32(kPlayerType, static_cast<uint32_t>(g.testChar));
    if (g.inCourse) { SyncFlags(); SyncPSwitch(); }
    if (g.inCourse && !g.tearingDown) { SeeToBlocks(); SeeToUsedBlocks(); }
    if (g.tileWreck != 0 && g.inCourse && g.courseFrames == g.tileWreck) {   // testing (tilewreck=N): what is drawn put wrong at every place told of
        const uint32_t map = Memory::Read32(Memory::Read32(kBgInstance) + 589824u + 2624u);
        for (const auto& [place, t] : g.tiles) {
            const uint32_t cx = (t.b >> 20) - Memory::Read16(map + 36), cy = ((t.b & 0xFFFF) >> 4) - Memory::Read16(map + 38), wide = Memory::Read16(map + 48);
            if ((t.a >> 24) != g.area || cx >= wide || cy >= Memory::Read16(map + 50)) continue;
            Memory::Write16(Memory::Read32(map + 40) + 2 * (wide * cy + cx), Memory::Read16(0x802EF9B8u + 2 * 3));
            OLOG("online: test: %u,%u drawn wrong\n", t.b >> 16, t.b & 0xFFFF);
        }
    }
    if (g.inCourse && !g.tearingDown) { SeeToHeldTiles(); SitOnCoinBrick(); }
    if (g.inCourse && g.courseFrames > 30) SyncStarCoins();
    else if (!g.inCourse) for (uint32_t& c : g.lastCoins) c = kCoinNotTaken;
    if (g.inCourse) { ItemsAhead(); TouchTaken(); }
    g.othersHere = false;
    for (int i = 1; i < kMaxPlayers && g.inCourse; ++i) g.othersHere = g.othersHere || (g.puppets[i].actor && g.puppets[i].shown);
    if (g.inCourse) {
        EatenMove();
        CheckWeAte();
        if (!g.tearingDown) JoinFollow(view);
        if (!g.tearingDown && !g.coop) WatchJumps(view);
        if (!g.tearingDown && !g.coop) { PlaceOurCar(); SeatAtStart(); SwayBowser(); RemakePuppets(view); }
        if (!g.tearingDown && g.coop && g.traceProfile == 8 && g.courseFrames % 30 == 0) TraceCars();
        if (!g.tearingDown && g.coop && g.traceProfile == 8 && g.autopilot >= 13 && g.courseFrames % 2 == 0 && CarOf(0) != 0 && CarOf(1) != 0) {
            const uint32_t a = CarOf(0), b = CarOf(1);
            OLOG("online: bump %u %lld %.2f %.2f %.2f %.2f\n", g.courseFrames, WallMs(), RdF(a + kActPos), RdF(a + kActPos + 4), RdF(b + kActPos), RdF(b + kActPos + 4));
        }
        if (!g.tearingDown && !g.coop) SeeToCars(view);   // (couch co-op: the game's own, each with its player)
        if (!g.tearingDown) FollowStageFrames(view);
    } else {
        g.join.following = false;
        g.eatenBy = 0;
        g.letOutAt = g.letOutFirst = 0;
        for (uint64_t& k : g.weAte) k = 0;
    }
    if (g.releasedPuppet != 0) {   // a player we held let go of: their game drops or throws them as fast
        const uint32_t a = g.puppets[g.releasedPuppet].actor;
        const auto pack = [](float v) { return static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(std::clamp(v, -500.0f, 500.0f) * 64.0f))); };
        if (g.inCourse && InRam(a)) {
            // Not held any more here: the links the stand-in's own state would clear, and its state
            // (a puppet runs none) back to idle, so it can be landed on again.
            Memory::Write32(a + kPyCarriedBy, 0);
            if (InRam(g.localPlayer) && Memory::Read32(g.localPlayer + kPyCarrying) == Memory::Read32(a)) {
                Memory::Write32(g.localPlayer + kPyCarrying, 0);
            }
            // As dAcPy_c::setThrowActor left it: forward speed (+268, by the thrower's facing); thrown up
            // (+236) at the game's own throw speed.
            const bool thrown = StateName(g.releasedState).find("RollSlip") != std::string::npos;
            SendPlayerAct(g.releasedPuppet, kActRelease, g.releasedState,
                          (pack(RdF(a + 268)) << 16) | pack(thrown ? RdF(kThrowSpeedY) : 0.0f));
            Puppet& pp = g.puppets[g.releasedPuppet];   // here it goes on as thrown until its game has it too
            pp.thrownFrames = 1;
            pp.simPos[0] = RdF(a + kActPos);
            pp.simPos[1] = RdF(a + kActPos + 4);
            pp.simSpeed[0] = RdF(a + 268);
            pp.simSpeed[1] = thrown ? RdF(kThrowSpeedY) : 0.0f;
            pp.groundY = InRam(g.localPlayer) ? RdF(g.localPlayer + kActPos + 4) : pp.simPos[1];
        }
        ResetPuppetState(g.releasedPuppet);
        g.releasedPuppet = 0;
    }
    if (!g.inCourse) g.carriedPuppet = g.carriedBy = 0;
    if (g.carriedBy != 0 && InRam(g.puppets[g.carriedBy].actor) && InRam(g.localPlayer)) {   // held: keep the stand-in holding us
        Memory::Write32(g.puppets[g.carriedBy].actor + kPyCarrying, Memory::Read32(g.localPlayer));
        NotBelowHolder(g.carriedBy, nullptr);
    }
    if (g.inCourse && g.courseFrames > 30 && !g.tearingDown) {
        StepTick();
        BounceTick(view);
        ThrownTick();
        DropResendTick(view);
        ClockTick();
        DamageTick(view);   // (before a hit changes who runs it)
        SyncEntities(view);
        CheckDeaths(view);
        IntroTell();
        RunScript(view);
        SyncTimer(view);
        CheckBossesBack();
    }

    // Testing: back on the map while the room plays on, go back in after a few seconds; if the room
    // stopped (everyone had left its course), ready again for it.
    if (g.arena > 0 && scene == kSceneWorldMap && g.arenaCourse != 0xFFFF && g.proposal == g.arenaCourse) {
        constexpr uint8_t kLevels[8] = {6, 6, 5, 5, 5, 6, 6, 7};
        const int w = g.proposal >> 8, l = g.proposal & 0xFF;
        const uint16_t next = l + 1 < kLevels[w & 7] ? static_cast<uint16_t>(g.proposal + 1) : static_cast<uint16_t>((w + 1) << 8);
        if (--g.arena <= 0 || (next >> 8) > 7) {
            g.arena = 0;
            g.autopilot = 9;
            OLOG("online: arena: every level done\n");
        } else {
            g.proposal = next;
            g.ready = false;
        }
    }
    if (g.tour && scene == kSceneWorldMap && g.tourCourse != 0xFFFF && g.proposal == g.tourCourse) {
        // Testing (tour): that course done, the next one (Newer's order; the next world after a world's last).
        uint16_t next = NextCourse(g.proposal, false);
        const LevelEntry* now = LevelOf(g.proposal);
        const LevelEntry* after = LevelOf(next);
        if (now == nullptr || after == nullptr || after->shown <= now->shown) next = NextCourse(g.proposal, true);
        if ((next >> 8) < (g.proposal >> 8)) {
            OLOG("online: tour: every course flown\n");
            g.tour = false;
        } else {
            OLOG("online: tour: next course %d-%d\n", (next >> 8) + 1, (next & 0xFF) + 1);
            g.proposal = next;
            g.ready = false;
        }
    }
    if (g.autopilot != 0 && scene == kSceneWorldMap && view.started && view.proposedCourse != kNoCourse &&
        !(g.tour && view.proposedCourse == g.tourCourse) && !(g.arenaCourse != 0xFFFF && view.proposedCourse == g.arenaCourse) &&
        g.pendingStart == kNoCourse && (g.seq % 600) == 0) {
        g.pendingStart = view.proposedCourse;
        g.startTries = 0;
#ifndef NSMBW_NEWER_CODE
    } else if (PlainMapWalkTest() != 0) {   // (testing the plain map: stay on it)
#endif
    } else if (g.autopilot != 0 && scene == kSceneWorldMap && !view.started && !g.ready && (g.seq % (g.arena > 0 ? 120 : 600)) == 0) {
        g.ready = true;
        OnlineClient::SetReady(true, g.proposal);
        OLOG("online: test: ready again\n");
    }
    // Course start from the room: from the world map (settled there for two seconds, no scene change
    // under way), the way the map itself starts a course.
    const uint32_t sceneWord = Memory::Read32(kSceneWord);
    const uint16_t nextScene = static_cast<uint16_t>(sceneWord >> 16);
    g.mapFrames = scene == kSceneWorldMap ? g.mapFrames + 1 : 0;
    if (g.pendingStart != kNoCourse) {
        if (g.inCourse && g.course == g.pendingStart) {
            g.pendingStart = kNoCourse;
        // (At once, in every game at the same moment: by a count of each game's own frames on the map, one player was in
        // up to four seconds before the other, and through the pipe to an auto-scroll before the other was made.)
        } else if (scene == kSceneWorldMap && g.mapFrames > 120 && (g.startTries == 0 || g.seq - g.startTriedAt >= 240)) {
            g.startTriedAt = g.seq;
            ODBG("online: on the map (scene word %08X), course %d-%d to start, try %u\n", sceneWord,
                 (g.pendingStart >> 8) + 1, (g.pendingStart & 0xFF) + 1, g.startTries + 1);
            // (The map leaves the scene it came from in the "next" half; only a course already on its
            // way in, 0x007, means wait.)
            if (g.startTries < 5 && nextScene != kSceneCourseIn && nextScene != kSceneStage) {
                ++g.startTries;
                StartCourse(g.pendingStart);
            }
        }
    }

    SendWorldSounds();
    if (!g.goneOff.empty()) GoneOffTick(view);
    if (g.inCourse) NotePeerScreens(view);
    if (g.inCourse && !g.tearingDown && !g.coop) DoorTick();
    PlayerState s;
    ReadLocal(s);
    if (s.course != kNoCourse) {
        ReadAutoScroll(s);
        const int other = ServerSlotOfPuppet(g.carriedBy != 0 ? g.carriedBy : g.carriedPuppet);   // (0: -1)
        s.autoFlags = static_cast<uint8_t>((s.autoFlags & 0x0F) | ((other + 1) << kAutoHoldShift));
        // How the clocks go, for the others to run them on by themselves.
        const uint32_t down = g.clockTimer - s.timer;
        s.timerStep = s.timer != 0 && g.clockTimer > s.timer && down < 0x1000 ? static_cast<int32_t>(down) : 0;
        s.stageStep = s.stageFrames == g.clockFrames + 1 ? 1 : 0;
        g.clockTimer = s.timer;
        g.clockFrames = s.stageFrames;
    } else {
        ReadMap(s);
#ifndef NSMBW_NEWER_CODE
        PlainMapTick(s);
#endif
    }
    s.seq = g.seq;
    OnlineClient::SubmitLocalState(s);
    if (g_debug && g.inCourse && g.courseFrames == 120) {
        std::map<int, std::string> kinds;
        for (const auto& [flag, actor] : g.flagToActor) {
            if (!InRam(actor) || Memory::Read32(actor + kActSpawnFlag) != flag) continue;
            std::string& k = kinds[Memory::Read8(actor + kActKind)];
            if (k.size() < 60) k += std::to_string(Profile(actor)) + " ";
        }
        std::string text;
        for (const auto& [kind, profiles] : kinds) text += "kind " + std::to_string(kind) + ": " + profiles + "; ";
        OLOG("online: %zu course sprites known in this area: %s\n", g.flagToKey.size(), text.c_str());
    }
    if (g_debug && g.inCourse && g.seq % 120 == 0) {
        if (InRam(g.localPlayer)) {
            OLOG("online: power-up now %u, changing to %u\n", Memory::Read32(g.localPlayer + kPyPowerup),
                 Memory::Read32(g.localPlayer + 0x14E0));
        }
        OLOG("online: me %.1f,%.1f area %u pw %u anim %u frame %.1f dir %u | kills sent %u got %u tiles sent %u got %u"
             " | entities sent %u followed %u, items out %u in %u (%zu here)\n",
             s.pos[0], s.pos[1], s.area, s.powerup, s.anim, s.animFrame, s.direction, g.sentKills, g.gotKills,
             g.sentTiles, g.gotTiles, g.sentEntities, g.appliedEntities, g.sentItems, g.gotItems, g.netItems.size());
        for (int i = 1; i < kMaxPlayers; ++i) {
            const Puppet& p = g.puppets[i];
            if (p.actor) {
                OLOG("online:  puppet %d (server slot %d) %s at %.1f,%.1f\n", i, ServerSlotOfPuppet(i) + 1,
                     p.shown ? "shown" : "hidden", RdF(p.actor + kActPos), RdF(p.actor + kActPos + 4));
            }
        }
    }
    g.autoHold = AutopilotButtons();
}

void FilterInput(uint32_t chan, WiiRemoteInput::KpadSample& sample) {
    if (chan == 0) ++g.frameCount;
    if (g.active && g.coop && chan == 1) {   // testing: the couch player 2's remote, as the script presses it
        WiiRemoteInput::KpadSample still;
        still.acc[1] = -1.0f;
        sample = still;
        if (g.inCourse && g.autopilot >= 11) sample.hold = FlyCar(GetPlayer(1), 1, true);
        else if (g.inCourse && g.seq >= g.coopFrom && g.seq < g.coopUntil) sample.hold = g.coopHold;
        if (g.inCourse && g.seq < g.coopShakeUntil) {
            static uint32_t phase2 = 0;
            sample.acc[1] += (phase2++ & 1u) != 0 ? 1.2f : -1.2f;
        }
        return;
    }
    // Frames run ahead unseen, and coming in by our clown car: nothing pressed (what is held would walk us off).
    if (g.active && !g.coop && chan == 0 && g.inCourse && (g.aheadRun || (g.join.car && g.join.following && (OurCarSeat() == 0 || g.introPhase != 1 || IntroTarget() == 0xFFFFFFFFu)))) {
        WiiRemoteInput::KpadSample still;
        still.acc[1] = -1.0f;
        still.hasNunchuk = sample.hasNunchuk;
        still.hasClassic = sample.hasClassic;
        sample = still;
        return;
    }
    if (g.active && chan == 0 && g.inCourse && InRam(g.localPlayer)) {
        const uint64_t at = (static_cast<uint64_t>(g.entries) << 32) | g.entryFrames;
        if (!g.replay.empty()) {   // testing: a recorded player plays, on the clock (before and after: still)
            WiiRemoteInput::KpadSample still;
            still.acc[1] = -1.0f;
            sample = still;
            const long long now = WallMs();
            if (g.replayAt == 0 || now < g.replayAt) return;
            const long long t = g.replayBase + (now - g.replayAt);
            while (g.replayIndex + 1 < g.replay.size() && g.replay[g.replayIndex + 1].first <= t) ++g.replayIndex;
            const auto& [wall, recorded] = g.replay[g.replayIndex];
            if (t < g.replay.front().first || t > g.replay.back().first + 50) return;
            sample = recorded;
            if (g.replayLogs < 1000 && (g.replayIndex % 300 == 0 || g.replayLogs == 0)) {
                ++g.replayLogs;
                OLOG("online: replay: recorded frame %zu of %zu (%lld ms in), at %.0f,%.0f\n", g.replayIndex, g.replay.size(),
                     t - g.replayBase, RdF(g.localPlayer + kActPos), RdF(g.localPlayer + kActPos + 4));
            }
            return;
        }
        if (g.recordFile != nullptr && at != g.recordedAt) {
            g.recordedAt = at;
            const uint32_t head[2] = {g.entries, g.entryFrames};
            const long long wall = WallMs();
            std::fwrite(head, sizeof head, 1, g.recordFile);
            std::fwrite(&wall, sizeof wall, 1, g.recordFile);
            std::fwrite(&sample, sizeof sample, 1, g.recordFile);
            std::fflush(g.recordFile);
        }
    }
    // Online, one player per game (another remote here would be a player no one else sees): the
    // game's "How many players?" picks 1 by itself, whatever is pressed meanwhile.
    if (g.active && chan == 0 && GameMenus::SelectPlayersState() == GameMenus::SelectPlayers::Choosing) {
        WiiRemoteInput::KpadSample still;
        still.acc[1] = -1.0f;
        still.hasNunchuk = sample.hasNunchuk;
        still.hasClassic = sample.hasClassic;
        sample = still;
        if (GameMenus::SelectPlayersSettled() && (g.frameCount % 16) < 4) {
            sample.hold = GameMenus::SelectPlayersCursor() == 0 ? kWpadTwo : kWpadRight;   // 2, or screen up to "1"
            if (g.onePlayerLogs++ < 3) OLOG("online: \"How many players?\": 1 (one player per game online)\n");
        }
        return;
    }
    if (!g.active || chan != 0 || g.autopilot == 0) return;
    // autopilot=9: into the course by itself, then yours to play (the test script can still move you).
    if (g.autopilot == 9 && g.inCourse) return;
    // Testing: the autopilot alone plays (a controller or keyboard in use on this PC reaches every
    // window, and would move the test players too).
    WiiRemoteInput::KpadSample still;
    still.acc[1] = -1.0f;
    still.hasNunchuk = sample.hasNunchuk;
    still.hasClassic = sample.hasClassic;
    sample = still;
    sample.hold = g.autoHold;
    if (g.seq < g.shakeUntil) {   // testing: the remote shaken (a spin), as the virtual remote shakes it
        static uint32_t phase = 0;
        sample.acc[1] += (phase++ & 1u) != 0 ? 1.2f : -1.2f;
    }
}

bool HandleSdlEvent(const SDL_Event& event) {
    if (!g.active || event.type != SDL_EVENT_KEY_DOWN || event.key.repeat) return false;
    const SDL_Scancode code = event.key.scancode;
    if (code == SDL_SCANCODE_F8) {
        // Back into the course the room is playing (after a miss sent us to the map, say).
        OnlineClient::View view;
        OnlineClient::GetView(view);
        if (view.started && view.proposedCourse != kNoCourse && !g.inCourse) {
            g.pendingStart = view.proposedCourse;
            g.startTries = 0;
        }
        return true;
    }
    if (code == SDL_SCANCODE_F7) {
        g.ready = !g.ready;
        OnlineClient::SetReady(g.ready, g.proposal);
        return true;
    }
    if (code == SDL_SCANCODE_F5 || code == SDL_SCANCODE_F6) {
        g.proposal = NextCourse(g.proposal, code == SDL_SCANCODE_F5);
        if (g.ready) OnlineClient::SetReady(true, g.proposal);
        return true;
    }
    return false;
}

// Each other player's name in small text over their head, where the course's camera shows them.
void DrawNameTags(const OnlineClient::View& view, ImDrawList* list) {
    if (!g.inCourse || g.tearingDown) return;
    const uint32_t param = Memory::Read32(kBgParameter);
    if (!InRam(param)) return;
    const float left = RdF(param + 0x38), top = RdF(param + 0x3C);
    const float width = RdF(param + 0x40), height = RdF(param + 0x44);
    if (!(width > 1.0f && height > 1.0f)) return;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float size = std::max(11.0f, 13.0f * display.y / 720.0f);
    ImFont* font = ImGui::GetFont();
    // In the font of the pause menu's options (its layout's T_tuzukeru / T_modoru: the message font),
    // white with a black outline; the overlay's own font while the game's is not loaded yet.
    static const std::shared_ptr<GameLayout::Font> tagFont = GameLayout::LoadFont("mj2d00_MessageFont_32_I4.brfnt");
    const bool gameFont = GameLayout::FontReady(tagFont.get());
    const GameLayout::View gv = GameLayout::GameView();
    constexpr float kTagUnits = 15.0f;   // its size in the game's layout units (456 to the picture's height)
    struct Tag {
        char text[OnlineProto::kNameLen + 8];
        ImVec2 extent;
        float cx, cy;
        bool offLeft, offRight, offTop, offBottom;
        int edge;   // off the screen: 0 left, 1 right, 2 top, 3 bottom (a corner counts as its side); -1 on it
    };
    Tag tags[kMaxPlayers];
    int count = 0;
    const float margin = 6.0f, arrow = size * 0.55f;
    for (int i = 1; i < kMaxPlayers; ++i) {
        const Puppet& pp = g.puppets[i];
        const int server = ServerSlotOfPuppet(i);
        if (!pp.shown || !InRam(pp.actor) || server < 0 || !view.peers[server].connected) continue;
        float x = RdF(pp.actor + kActPos), y = RdF(pp.actor + kActPos + 4);
        const uint32_t power = Memory::Read32(pp.actor + kPyPowerup);
        const auto ate = g.yoshis.find(g.weAte[i]);
        const bool inOurs = g.weAte[i] != 0 && ate != g.yoshis.end() && InRam(ate->second) && Memory::Read8(pp.actor + kActEatStage) == 2;
        if (inOurs) {   // in our Yoshi's mouth: over that (their game's report of it lags behind our Yoshi)
            x = RdF(ate->second + kActPos);
            y = RdF(ate->second + kActPos + 4);
        }
        float head = inOurs ? 44.0f : (power == 0 || power == 3) ? 22.0f : (power == 4 ? 44.0f : 36.0f);   // small, mini / big / propeller
        if (g.carriedBy == i && InRam(g.localPlayer)) {   // holding us up: the name goes above us
            const uint32_t mine = Memory::Read32(g.localPlayer + kPyPowerup);
            head = RdF(g.localPlayer + kActPos + 4) - y + ((mine == 0 || mine == 3) ? 22.0f : (mine == 4 ? 44.0f : 36.0f));
        }
        const float sx = (x - left) / width * display.x;
        const float sy = (top - (y + head)) / height * display.y;
        Tag& t = tags[count++];
        std::snprintf(t.text, sizeof(t.text), "%s", view.peers[server].name[0] ? view.peers[server].name : "?");
        if (gameFont) {
            const std::u16string text = GameLayout::Utf16(t.text);
            t.extent = ImVec2(GameLayout::MeasureText(*tagFont, text, kTagUnits) * gv.scale,
                              GameLayout::LineHeight(*tagFont, kTagUnits) * gv.scale);
        } else {
            t.extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, t.text);
        }
        // Off the screen: kept at its edge, nearest to where they are, with a pointer their way.
        const float minX = margin + t.extent.x * 0.5f + 3.0f, maxX = display.x - margin - t.extent.x * 0.5f - 3.0f;
        const float minY = margin + t.extent.y + 1.0f, maxY = display.y - margin - 1.0f;
        const float feetY = (top - y) / height * display.y;   // below the screen: their feet are what is off it
        t.offLeft = sx < 0.0f;
        t.offRight = sx > display.x;
        t.offTop = sy < minY && feetY < 0.0f;
        t.offBottom = sy > display.y;
        t.edge = t.offLeft ? 0 : t.offRight ? 1 : t.offTop ? 2 : t.offBottom ? 3 : -1;
        t.cx = std::clamp(sx, minX + (t.offLeft ? arrow : 0.0f), maxX - (t.offRight ? arrow : 0.0f));
        t.cy = std::clamp(sy, minY + (t.offTop ? arrow : 0.0f), maxY - (t.offBottom ? arrow : 0.0f));
    }
    // Several off the same edge: stacked along it (no two on top of each other), each as near to where
    // its player is as the others leave room for; the stack kept on the screen.
    const float gap = 3.0f;
    for (int edge = 0; edge < 4; ++edge) {
        Tag* group[kMaxPlayers];
        int n = 0;
        for (int i = 0; i < count; ++i) if (tags[i].edge == edge) group[n++] = &tags[i];
        if (n < 2) continue;
        const bool vertical = edge <= 1;   // left / right: a column; top / bottom: a row
        auto pos = [&](Tag* t) -> float& { return vertical ? t->cy : t->cx; };
        auto len = [&](Tag* t) { return (vertical ? t->extent.y + 2.0f : t->extent.x + 6.0f + (t->offLeft || t->offRight ? arrow + 4.0f : 0.0f)) + gap; };
        std::sort(group, group + n, [&](Tag* a, Tag* b) { return pos(a) < pos(b); });
        // cy is a tag's bottom, cx its middle: the room a tag takes is [pos - before, pos + after].
        auto before = [&](Tag* t) { return vertical ? len(t) : len(t) * 0.5f; };
        auto after = [&](Tag* t) { return vertical ? 0.0f : len(t) * 0.5f; };
        for (int k = 1; k < n; ++k) {
            const float least = pos(group[k - 1]) + after(group[k - 1]) + before(group[k]);
            if (pos(group[k]) < least) pos(group[k]) = least;
        }
        const float lo = vertical ? margin + 1.0f : margin;
        const float hi = vertical ? display.y - margin - 1.0f : display.x - margin;
        const float over = pos(group[n - 1]) + after(group[n - 1]) - hi;
        if (over > 0.0f) {
            for (int k = 0; k < n; ++k) pos(group[k]) -= over;
            // Pushed back past the other end: from there on, in order (more names than room: they overlap last).
            float least = lo + before(group[0]);
            for (int k = 0; k < n; ++k) {
                if (pos(group[k]) < least) pos(group[k]) = least;
                if (k + 1 < n) least = pos(group[k]) + after(group[k]) + before(group[k + 1]);
            }
        }
    }
    for (int i = 0; i < count; ++i) {
        const Tag& t = tags[i];
        const bool off = t.edge >= 0;
        const ImVec2 extent = t.extent;
        const ImVec2 at(t.cx - extent.x * 0.5f, t.cy - extent.y);
        if (off) {
            // A small triangle on the side they are off toward.
            const ImU32 c = IM_COL32(255, 255, 255, 235);
            const float mx = at.x + extent.x * 0.5f, my = at.y + extent.y * 0.5f, a = arrow;
            if (t.offLeft) list->AddTriangleFilled(ImVec2(at.x - 4.0f - a, my), ImVec2(at.x - 4.0f, my - a * 0.7f), ImVec2(at.x - 4.0f, my + a * 0.7f), c);
            if (t.offRight) list->AddTriangleFilled(ImVec2(at.x + extent.x + 4.0f + a, my), ImVec2(at.x + extent.x + 4.0f, my - a * 0.7f), ImVec2(at.x + extent.x + 4.0f, my + a * 0.7f), c);
            if (t.offTop) list->AddTriangleFilled(ImVec2(mx, at.y - 3.0f - a), ImVec2(mx - a * 0.7f, at.y - 3.0f), ImVec2(mx + a * 0.7f, at.y - 3.0f), c);
            if (t.offBottom) list->AddTriangleFilled(ImVec2(mx, at.y + extent.y + 3.0f + a), ImVec2(mx - a * 0.7f, at.y + extent.y + 3.0f), ImVec2(mx + a * 0.7f, at.y + extent.y + 3.0f), c);
            // (outlined in black, like the name)
            const ImU32 k = IM_COL32(0, 0, 0, 235);
            if (t.offLeft) list->AddTriangle(ImVec2(at.x - 4.0f - a, my), ImVec2(at.x - 4.0f, my - a * 0.7f), ImVec2(at.x - 4.0f, my + a * 0.7f), k, 1.5f);
            if (t.offRight) list->AddTriangle(ImVec2(at.x + extent.x + 4.0f + a, my), ImVec2(at.x + extent.x + 4.0f, my - a * 0.7f), ImVec2(at.x + extent.x + 4.0f, my + a * 0.7f), k, 1.5f);
            if (t.offTop) list->AddTriangle(ImVec2(mx, at.y - 3.0f - a), ImVec2(mx - a * 0.7f, at.y - 3.0f), ImVec2(mx + a * 0.7f, at.y - 3.0f), k, 1.5f);
            if (t.offBottom) list->AddTriangle(ImVec2(mx, at.y + extent.y + 3.0f + a), ImVec2(mx - a * 0.7f, at.y + extent.y + 3.0f), ImVec2(mx + a * 0.7f, at.y + extent.y + 3.0f), k, 1.5f);
        }
        // White, outlined in black: the black drawn around it first (8 ways), then the white on top.
        static const float kAround[8][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-0.7f, -0.7f}, {0.7f, -0.7f}, {-0.7f, 0.7f}, {0.7f, 0.7f}};
        if (gameFont) {
            const std::u16string text = GameLayout::Utf16(t.text);
            const float lx = (at.x + extent.x * 0.5f - gv.centerX) / gv.scale;
            const float ly = (gv.centerY - (at.y + extent.y * 0.5f)) / gv.scale;
            const float o = std::max(1.2f / gv.scale, kTagUnits * 0.08f);   // the outline's width, in layout units
            for (const auto& d : kAround) {
                GameLayout::DrawText(list, gv, *tagFont, text, lx + d[0] * o, ly + d[1] * o, kTagUnits, 0x000000FFu,
                                     0x000000FFu, 1.0f, 1, 1);
            }
            GameLayout::DrawText(list, gv, *tagFont, text, lx, ly, kTagUnits, 0xFFFFFFFFu, 0xFFFFFFFFu, 1.0f, 1, 1);
        } else {
            const float o = std::max(1.0f, size * 0.08f);
            for (const auto& d : kAround) {
                list->AddText(font, size, ImVec2(at.x + d[0] * o, at.y + d[1] * o), IM_COL32(0, 0, 0, 255), t.text);
            }
            list->AddText(font, size, at, IM_COL32(255, 255, 255, 255), t.text);
        }
    }
}

void DrawOverlay(bool fileSelect) {
    if (!g.active) return;
    OnlineClient::View view;
    OnlineClient::GetView(view);
    ImDrawList* list = ImGui::GetForegroundDrawList();
    if (g.aheadCover > 0.0f) {   // catching up with a boss's intro (RunAhead)
        const ImVec2 all = ImGui::GetIO().DisplaySize;
        list->AddRectFilled(ImVec2(0, 0), all, IM_COL32(0, 0, 0, static_cast<int>(255.0f * std::min(g.aheadCover, 1.0f))));
    }
    if (g.aheadCover < 0.5f) DrawNameTags(view, list);
    const float scale = ImGui::GetIO().DisplaySize.y / 720.0f;
    const float size = 18.0f * (scale < 0.7f ? 0.7f : scale);
    ImFont* font = ImGui::GetFont();
    float y = ImGui::GetIO().DisplaySize.y * 0.2f;
    auto line = [&](const std::string& text, ImU32 color) {
        list->AddText(font, size, ImVec2(9.0f, y + 1.0f), IM_COL32(0, 0, 0, 200), text.c_str());
        list->AddText(font, size, ImVec2(8.0f, y), color, text.c_str());
        y += size * 1.15f;
    };
    char buf[160];
    const OnlineClient::Config& cfg = OnlineClient::GetConfig();
    std::snprintf(buf, sizeof(buf), "Online - room \"%s\" - %s", cfg.room.c_str(),
                  view.connected ? "connected" : view.status.c_str());
    const ImU32 stateColor = view.connected ? IM_COL32(140, 255, 140, 255) : IM_COL32(255, 200, 90, 255);
    if (fileSelect) {   // the files are where the lines go: just the state and how many are here
        std::string text = buf;
        int here = 0;
        for (const OnlineClient::PeerView& p : view.peers) here += p.connected ? 1 : 0;
        if (view.connected && here > 0) text += here == 1 ? " - 1 player" : " - " + std::to_string(here) + " players";
        y = ImGui::GetIO().DisplaySize.y - size * 1.3f;
        line(text, stateColor);
        return;
    }
    line(buf, stateColor);
    if (!g.inCourse) {
        if (view.started && view.proposedCourse != kNoCourse) {
            std::snprintf(buf, sizeof(buf), "Room is playing %s - F8 to join", CourseLabel(view.proposedCourse).c_str());
        } else {
            const LevelEntry* picked = LevelOf(g.proposal);
#ifndef NSMBW_NEWER_CODE
            if (picked != nullptr && picked->name.empty()) picked = nullptr;   // (the disc's courses have no names: no "()")
#endif
            std::snprintf(buf, sizeof(buf), "F7 Ready: %s   F5/F6 course: %s%s%s%s", g.ready ? "YES" : "no",
                          CourseLabel(g.proposal).c_str(), picked != nullptr ? " (" : "",
                          picked != nullptr ? picked->name.c_str() : "", picked != nullptr ? ")" : "");
        }
        line(buf, IM_COL32(255, 255, 255, 230));
    }
    for (int i = 0; i < kMaxPlayers; ++i) {
        const OnlineClient::PeerView& p = view.peers[i];
        if (!p.connected) continue;
        const bool me = i == view.localSlot;
        const char* where = "menus";
        char course[48];
        if (p.course != kNoCourse) {
            std::snprintf(course, sizeof(course), "in %s", CourseLabel(p.course).c_str());
            where = course;
        }
        const bool stale = !me && p.samples > 0 && OnlineClient::NowMs() - p.recent[0].arrivedMs > 1500.0;
        std::snprintf(buf, sizeof(buf), "P%d %s%s - %s%s%s", i + 1, p.name, me ? " (you)" : "", where,
                      p.ready ? " - ready" : "", stale ? " - lagging" : "");
        line(buf, me ? IM_COL32(255, 255, 160, 255) : stale ? IM_COL32(255, 140, 120, 255) : IM_COL32(220, 230, 255, 255));
    }
}

#ifndef NSMBW_NEWER_CODE
// ---- the other players on the disc's own game's world map (none of this is in a Newer build) ----
// The disc's map has one figure that walks the paths (daWmPlayer_c, WM_PLAYER) and four more that follow it in
// couch co-op (daWmSubPlayer_c, WM_SUBPLAYER, one for each player number, made with every map and not shown
// for players who are not in). Online each game has one player, so the four are free: every game sends where
// its own figure is (a state with no course; stageFrames says which world's map), and a game on the same map
// shows each other player with one of the four, posed from that. It runs none of its own following there.
// The game counts a figure that is shown (+292) as a player in the game, and the walking one waits for it: so one
// that shows another player is marked shown only while it is drawn (dWmActor_c::preDraw to its own draw).
// Standing on our space, they line up behind our figure, back along the way it came, as couch co-op's do.
extern "C" void func_808EB300(CpuContext* ctx);   // daWmSubPlayer_c::execute
extern "C" void func_808EB6B0(CpuContext* ctx);   // daWmSubPlayer_c::draw
extern "C" void func_808EB720(CpuContext* ctx);   // daWmSubPlayer_c::doDelete
extern "C" void func_800F2910(CpuContext* ctx);   // dWmActor_c::preDraw
namespace {
constexpr uint32_t kWmProfPlayer = 660;
constexpr uint32_t kWmWorldNo = 0x8042A24Du;          // dScWMap_c::getWorldNo()
constexpr uint32_t kWmPlayerTypes = 0x80354E60u;      // the character of each player number
constexpr uint32_t kWmPos = 172, kWmScale = 220, kWmAngle = 256, kWmShown = 292;
constexpr uint32_t kWmLeaderMdl = 464;                // daWmPlayer_c: its dPyMdlMng_c is at +460, the model at its +4
constexpr uint32_t kWmSubMng = 460, kWmSubNumber = 520, kWmSubDrawn = 616, kWmSubShadow = 660, kWmSubSize = 748;
constexpr uint32_t kWmFnSize = 0x80100A00u;           // the figure's size by its power-up
constexpr uint32_t kWmFnMngCalc = 0x800D6F40u;        // dPyMdlMng_c::calc(mVec3_c, mAng3_c, mVec3_c)
constexpr uint32_t kWmFnShadow = 0x800F6810u;         // dWmDemoActor_c::CalcShadow(f, f, f, f)
constexpr uint32_t kWmKeyTag = 0x574D0000u;           // "WM": the key is this and the world

struct PlainMap {
    uint32_t frames = 0;             // on the map, in a row
    uint32_t key = 0;                // which map we are on (0: none, or our figure not there)
    int who[4] = {-1, -1, -1, -1};   // the player each of the four figures shows
    bool was[4] = {};                // it showed one last frame
    PlayerState pose[4];
    bool posed[4] = {};              // put where its player is this frame: to be drawn
    // The map has one model for each character, and our own figure draws with the one of its character (a figure's
    // own): so a player shown here gets a model made for them (dPyMdlMng_c, by character), which their figure
    // draws with while it shows them. Made when first needed, gone with the figure.
    uint32_t figure[4] = {};         // the actor these belong to
    uint32_t own[4] = {};            // the figure's own dPyMdlMng_c
    uint32_t made[4][4] = {};        // ours, by character
    uint32_t drawWith[4] = {};       // the one it shows its player with now
    float off[4][2] = {};            // each one's step aside, to its place in a line (x, z)
    float distance[4] = {};          // how far each was from our space
    int place[4] = {};
    float node[2] = {};              // the space our figure stands on (x, z), while standing
    bool standing = false;           // our figure: on a space, not walking
    uint32_t still = 0;              // frames it has not moved
    float ownPos[3] = {};            // our own figure
    float back[2] = {-1.0f, 0.0f};   // where the line behind it goes (x, z): against the way it last walked
    bool ownKnown = false;
    uint32_t logged = 0;
};
// (The other game's map: 28 between two, 45 near, 2.5 a frame, on spaces about 36 across; this one's are about 48.)
constexpr float kWmLineGap = 38.0f;    // between two in the line
constexpr float kWmLineNear = 60.0f;   // coming to the space: this near, they begin to go to their place
constexpr float kWmLineStep = 3.4f;    // how fast they walk to it, a frame
constexpr uint32_t kWmMdlCharacter = 337, kWmMdlPower = 338;
PlainMap g_pm;

void PlainMapDump(uint32_t frames) {
    static std::unordered_set<uint32_t> seen;
    for (uint32_t prof = 0; prof < 760; ++prof) {
        uint32_t a = 0;
        for (int n = 0; n < 8; ++n) {
            GuestCall find;
            find.c->gpr[3] = prof;
            find.c->gpr[4] = a;
            a = find.Run(0x80162D50u);   // fManager_c::searchBaseByProfName
            if (!InRam(a)) break;
            const uint32_t vt = Memory::Read32(a + 0x60);
            OLOG("online: mapdump %u p%u %08X kind %u settings %08X vt %08X pos %.1f %.1f %.1f angle %04X %04X %04X shown %u\n", frames, prof, a, Memory::Read8(a + 14),
                 Memory::Read32(a + 4), vt, RdF(a + 172), RdF(a + 176), RdF(a + 180), Memory::Read16(a + 256), Memory::Read16(a + 258), Memory::Read16(a + 260), Memory::Read8(a + 292));
            if (InRam(vt) && seen.insert(vt).second) {
                std::string line;
                char b[16];
                for (int i = 0; i < 40; ++i) { std::snprintf(b, sizeof(b), " %08X", Memory::Read32(vt + 4 * i)); line += b; }
                OLOG("online: mapvt %08X:%s\n", vt, line.c_str());
            }
        }
    }
}

// Once a frame while no course runs: our own figure for the others, and who each of the four shows.
void PlainMapTick(PlayerState& s) {
    static const bool dump = std::getenv("NSMBW_MAPDUMP") != nullptr;
    for (int i = 0; i < 4; ++i) g_pm.who[i] = -1;
    g_pm.key = 0;
    if (Memory::Read16(kNowScene) != kSceneWorldMap) { g_pm.frames = 0; g_pm.ownKnown = false; return; }
    ++g_pm.frames;
    if (dump && g_pm.frames % 180 == 60) PlainMapDump(g_pm.frames);
    GuestCall find;
    find.c->gpr[3] = kWmProfPlayer;
    find.c->gpr[4] = 0;
    const uint32_t own = find.Run(0x80162D50u);   // fManager_c::searchBaseByProfName
    if (!InRam(own) || g_pm.frames < 10) return;
    const uint32_t key = kWmKeyTag | (Memory::Read8(kWmWorldNo) + 1u);
    const uint32_t mdl = Memory::Read32(own + kWmLeaderMdl);
    {   // where the line behind us goes
        float now3[3];
        for (int i = 0; i < 3; ++i) now3[i] = RdF(own + kWmPos + 4 * i);
        if (g_pm.ownKnown) {
            const float dx = now3[0] - g_pm.ownPos[0], dz = now3[2] - g_pm.ownPos[2];
            const float len = std::sqrt(dx * dx + dz * dz);
            if (len > 0.5f && len < 100.0f) { g_pm.back[0] = -dx / len; g_pm.back[1] = -dz / len; }
            g_pm.still = len < 0.01f ? g_pm.still + 1 : 0;
        }
        g_pm.standing = g_pm.still >= 6;
        if (g_pm.standing) { g_pm.node[0] = now3[0]; g_pm.node[1] = now3[2]; }
        for (int i = 0; i < 3; ++i) g_pm.ownPos[i] = now3[i];
        g_pm.ownKnown = true;
    }
    if (Memory::Read8(own + kWmShown) != 0 && InRam(mdl)) {
        s.stageFrames = key;
        s.autoFlags = g_pm.standing ? kAutoOnGround : 0;   // (standing on a space, which, and where our line goes: as the other game's map says it)
        for (int i = 0; i < 2; ++i) { s.autoPos[i] = g_pm.node[i]; s.scroll[i] = g_pm.back[i]; }
        if (Memory::Read8(mdl + kWmMdlCharacter) <= 3) s.character = Memory::Read8(mdl + kWmMdlCharacter);   // (the figure's own)
        for (int i = 0; i < 3; ++i) s.pos[i] = RdF(own + kWmPos + 4 * i);
        s.speed[0] = RdF(own + kWmScale);
        s.rot[1] = static_cast<int16_t>(Memory::Read16(own + kWmAngle + 2));
        s.anim = static_cast<uint16_t>(Memory::Read32(mdl + kMdlAnm));
        s.powerup = Memory::Read8(mdl + kWmMdlPower);
        if (BanmOk(mdl + kMdlBanm)) {
            GuestCall f;
            f.c->gpr[3] = mdl + kMdlBanm;
            f.Run(kFnBanmGetFrame);
            s.animFrame = static_cast<float>(f.c->fpr[1].d);
            GuestCall r;
            r.c->gpr[3] = mdl + kMdlBanm;
            r.Run(kFnBanmGetRate);
            s.animRate = static_cast<float>(r.c->fpr[1].d);
        }
    }
    g_pm.key = key;

    // The others on this map: each to a free figure, one of their own character if there is one.
    OnlineClient::View view;
    OnlineClient::GetView(view);
    const double now = OnlineClient::NowMs();
    int shown = 0;
    // The four figures by their number, and whose character each one's model is.
    uint32_t subs[4] = {};
    int subChar[4] = {-1, -1, -1, -1};
    int ownIdx = -1;
    for (uint32_t a = 0, n = 0; n < 8; ++n) {
        GuestCall next;
        next.c->gpr[3] = 661;
        next.c->gpr[4] = a;
        a = next.Run(0x80162D50u);
        if (!InRam(a)) break;
        const uint32_t number = Memory::Read32(a + kWmSubNumber);
        const uint32_t mng = number < 4 && g_pm.figure[number] == a ? g_pm.own[number] : Memory::Read32(a + kWmSubMng);
        const uint32_t model = InRam(mng) ? Memory::Read32(mng + 4) : 0;
        if (number >= 4 || !InRam(model)) continue;
        if (model == mdl) ownIdx = static_cast<int>(number);   // our own player's figure: the last to show another with
        subs[number] = a;
        subChar[number] = Memory::Read8(model + kWmMdlCharacter);
    }
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < OnlineProto::kMaxPlayers; ++i) {
            const OnlineClient::PeerView& p = view.peers[i];
            if (i == view.localSlot || !p.connected) continue;
            bool has = false;
            for (int k = 0; k < 4; ++k) has = has || g_pm.who[k] == i;
            if (has) continue;
            Pose pose;
            if (!PeerPose(p, now, pose)) continue;
            const PlayerState& t = pose.s;
            if (t.course != kNoCourse || t.stageFrames != key || !std::isfinite(t.pos[0]) || !std::isfinite(t.pos[1]) || !std::isfinite(t.pos[2])) continue;
            for (int k = 0; k < 4; ++k) {
                if (g_pm.who[k] >= 0 || subs[k] == 0 || (pass == 0 && k == ownIdx)) continue;
                g_pm.who[k] = i;
                g_pm.pose[k] = t;
                ++shown;
                break;
            }
        }
    }
    if (g_pm.frames % 600 == 120 && g_pm.logged < 40) {
        ++g_pm.logged;
        {
            GuestCall cut;
            cut.c->gpr[3] = Memory::Read32(0x8042A1ACu);   // dCsSeqMng_c
            const uint32_t name = InRam(cut.c->gpr[3]) ? cut.Run(0x801015E0u) : 0xFFFFu;   // GetCutName
            for (int k = 0; k < 4; ++k) {
                if (subs[k] == 0 || g_pm.who[k] < 0) continue;
                OLOG("online: map: figure %d at %.0f,%.0f,%.0f scale %.2f shown %u flag424 %u; ours at %.0f,%.0f,%.0f scale %.2f shown %u flag424 %u\n", k + 1,
                     RdF(subs[k] + kWmPos), RdF(subs[k] + kWmPos + 4), RdF(subs[k] + kWmPos + 8), RdF(subs[k] + kWmScale), Memory::Read8(subs[k] + kWmShown), Memory::Read8(subs[k] + 424),
                     RdF(own + kWmPos), RdF(own + kWmPos + 4), RdF(own + kWmPos + 8), RdF(own + kWmScale), Memory::Read8(own + kWmShown), Memory::Read8(own + 424));
            }
            OLOG("online: map: the map's sequence is at cut %d; figures ready %u %u %u %u, shown %u %u %u %u\n", static_cast<int>(name),
                 subs[0] ? Memory::Read8(subs[0] + 313) : 9u, subs[1] ? Memory::Read8(subs[1] + 313) : 9u, subs[2] ? Memory::Read8(subs[2] + 313) : 9u, subs[3] ? Memory::Read8(subs[3] + 313) : 9u,
                 subs[0] ? Memory::Read8(subs[0] + 292) : 9u, subs[1] ? Memory::Read8(subs[1] + 292) : 9u, subs[2] ? Memory::Read8(subs[2] + 292) : 9u, subs[3] ? Memory::Read8(subs[3] + 292) : 9u);
        }
        OLOG("online: map: world %u, we (character %u, power %u) are at %.0f,%.0f,%.0f, %d other player(s) shown here (figures' characters %d %d %d %d show players %d %d %d %d)\n",
             Memory::Read8(kWmWorldNo) + 1u, InRam(mdl) ? Memory::Read8(mdl + kWmMdlCharacter) : 99u, InRam(mdl) ? Memory::Read8(mdl + kWmMdlPower) : 99u,
             RdF(own + kWmPos), RdF(own + kWmPos + 4), RdF(own + kWmPos + 8), shown, subChar[0], subChar[1], subChar[2], subChar[3],
             g_pm.who[0] + 1, g_pm.who[1] + 1, g_pm.who[2] + 1, g_pm.who[3] + 1);
    }
}
} // namespace

// One of the four: showing another player, it is put where they are and only its model runs (the end of its
// own execute: the size by power-up, the model's matrix and animation, the shadow). Else the game's own.
// The figure's own model back in its place (before anything of the game's own looks at it).
void PlainFigureOwnModel(uint32_t fig, uint32_t number) {
    if (number >= 4) return;
    if (g_pm.figure[number] != fig) {   // a new map: what we made went with the last one's figures
        g_pm.figure[number] = fig;
        g_pm.own[number] = Memory::Read32(fig + kWmSubMng);
        for (uint32_t& m : g_pm.made[number]) m = 0;
        g_pm.was[number] = false;
    }
    Memory::Write32(fig + kWmSubMng, g_pm.own[number]);
}

// A model of this character for the figure: 0 when it cannot be made.
uint32_t PlainFigureModelFor(uint32_t number, uint32_t character, uint32_t powerup) {
    if (number >= 4 || character > 3) return 0;
    uint32_t& mine = g_pm.made[number][character];
    if (mine != 0) return mine;
    GuestCall room;   // operator new(size, heap, align): the heap the game's own player models are on
    room.c->gpr[3] = 12;
    room.c->gpr[4] = Memory::Read32(0x80377C48u);
    room.c->gpr[5] = 4;
    const uint32_t mng = room.Run(0x802B9240u);
    if (!InRam(mng)) return 0;
    GuestCall ct;   // dPyMdlMng_c::dPyMdlMng_c(ModelType): the character
    ct.c->gpr[3] = mng;
    ct.c->gpr[4] = character;
    ct.Run(0x800D6CC0u);
    if (!InRam(Memory::Read32(mng + 4))) return 0;
    uint32_t player = 0;   // (a player number of that character, as the game's own figures give)
    for (uint32_t n = 0; n < 4; ++n) if (Memory::Read32(kWmPlayerTypes + 4 * n) == character) player = n;
    GuestCall make;   // dPyMdlMng_c::create(player, power-up, scene type 1: the map)
    make.c->gpr[3] = mng;
    make.c->gpr[4] = player;
    make.c->gpr[5] = powerup <= 6 ? powerup : 0;
    make.c->gpr[6] = 1;
    make.Run(0x800D6DF0u);
    mine = mng;
    OLOG("online: map: a model of character %u made for figure %u (it says character %u)\n", character, number + 1,
         Memory::Read8(Memory::Read32(mng + 4) + kWmMdlCharacter));
    return mine;
}

extern "C" void Online_PlainSubFigureDelete(CpuContext* ctx) {   // daWmSubPlayer_c::doDelete
    const uint32_t fig = ctx->gpr[3];
    const uint32_t number = InRam(fig) ? Memory::Read32(fig + kWmSubNumber) : 4;
    if (number < 4 && g_pm.figure[number] == fig) {
        Memory::Write32(fig + kWmSubMng, g_pm.own[number]);
        for (uint32_t& m : g_pm.made[number]) {
            if (m == 0) continue;
            GuestCall dt;   // dPyMdlMng_c::~dPyMdlMng_c, and freed
            dt.c->gpr[3] = m;
            dt.c->gpr[4] = 1;
            dt.Run(0x800D6E00u);
            m = 0;
        }
        g_pm.figure[number] = 0;
        g_pm.was[number] = false;
        g_pm.posed[number] = false;
    }
    ctx->gpr[3] = fig;
    func_808EB720(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x808EB720, Online_PlainSubFigureDelete, "Online_PlainSubFigureDelete_808eb720");

extern "C" void Online_PlainSubFigureExecute(CpuContext* ctx) {
    const uint32_t fig = ctx->gpr[3];
    const uint32_t number = InRam(fig) ? Memory::Read32(fig + kWmSubNumber) : 4;
    if (InRam(fig)) PlainFigureOwnModel(fig, number);
    uint32_t mng = InRam(fig) ? Memory::Read32(fig + kWmSubMng) : 0;
    uint32_t mdl = InRam(mng) ? Memory::Read32(mng + 4) : 0;
    static const bool off = std::getenv("NSMBW_NOMAPFIG") != nullptr;   // (testing: the game as it is without this)
    const bool ours = !off && g.active && number < 4 && g_pm.who[number] >= 0 && g_pm.key != 0 && InRam(mdl) && Memory::Read16(kNowScene) == kSceneWorldMap;
    if (number < 4) g_pm.posed[number] = false;
    if (number < 4 && !ours && g_pm.was[number]) {   // that player left the map: the game's own again
        g_pm.was[number] = false;
        Memory::Write8(fig + kWmShown, 0);
        OLOG("online: map: figure %u shows nobody now\n", number + 1);
    }
    // The game's own execute first, always. Not shown (as every one of these is online), it does what the map's
    // sequence waits for from each figure every frame (it says it is ready, +313) and nothing else: left out, the
    // map never gets going (no music, nobody can walk).
    if (InRam(fig) && ours) Memory::Write8(fig + kWmShown, 0);
    func_808EB300(ctx);
    if (!ours) return;
    const PlayerState& t = g_pm.pose[number];
    mng = PlainFigureModelFor(number, t.character, t.powerup);
    mdl = InRam(mng) ? Memory::Read32(mng + 4) : 0;
    if (!InRam(mdl)) return;
    g_pm.drawWith[number] = mng;   // (the figure's own stays in its place: our own figure looks its model up there. Ours is put in only while it draws)
    const bool fresh = !g_pm.was[number];   // (just come: straight to their place)
    if (fresh) {
        g_pm.off[number][0] = g_pm.off[number][1] = 0.0f;
        g_pm.place[number] = 0;
        g_pm.distance[number] = 1.0e9f;
    }
    if (!g_pm.was[number]) {
        g_pm.was[number] = true;
        OLOG("online: map: figure %u (character %u) shows player %d (character %u, power %u) at %.0f,%.0f,%.0f\n", number + 1,
             Memory::Read8(mdl + kWmMdlCharacter), g_pm.who[number] + 1, t.character, t.powerup, t.pos[0], t.pos[1], t.pos[2]);
    }
    g_pm.posed[number] = true;   // (shown while drawn: Online_PlainMapPreDraw)
    // Their power-up (the model's own way: dPyMdlBase_c::setPlayerMode, its vtable +48).
    if (t.powerup <= 6 && Memory::Read8(mdl + kWmMdlPower) != t.powerup) {
        GuestCall power;
        power.c->gpr[3] = mdl;
        power.c->gpr[4] = t.powerup;
        power.Run(Memory::Read32(Memory::Read32(mdl) + 48));
    }
    // Where they are, and their place in the line: the rules of the other game's map (MapOthers). Ours stays on the
    // middle of its space; one standing on our space (or coming to it) stands behind it, the way we came, in the
    // order of the room; others standing on one space line up behind the first of them. They walk to their place.
    const bool standing = (t.autoFlags & kAutoOnGround) != 0;
    const auto sameSpace = [](const float* a, const float* b) { return std::fabs(a[0] - b[0]) < 2.0f && std::fabs(a[1] - b[1]) < 2.0f; };
    const float dx = t.pos[0] - g_pm.node[0], dz = t.pos[2] - g_pm.node[1];
    const float distance = std::sqrt(dx * dx + dz * dz);
    const bool coming = !standing && g_pm.standing && distance < kWmLineNear && distance < g_pm.distance[number];
    const bool withUs = g_pm.standing && ((standing && sameSpace(t.autoPos, g_pm.node)) || coming);
    g_pm.distance[number] = distance;
    const float* back = g_pm.back;
    int place = withUs ? 1 : 0;
    for (int k = 0; k < 4; ++k) {
        if (g_pm.who[k] < 0 || g_pm.who[k] >= g_pm.who[number]) continue;   // (those before them in the room)
        const PlayerState& o = g_pm.pose[k];
        if ((o.autoFlags & kAutoOnGround) == 0 || !(withUs ? sameSpace(o.autoPos, g_pm.node) : standing && sameSpace(o.autoPos, t.autoPos))) continue;
        if (!withUs && place == 0) back = o.scroll;
        ++place;
    }
    const float share = coming ? 1.0f - distance / kWmLineNear : 1.0f;
    const float want[2] = {back[0] * kWmLineGap * static_cast<float>(place) * share, back[1] * kWmLineGap * static_cast<float>(place) * share};
    float step[2] = {want[0] - g_pm.off[number][0], want[1] - g_pm.off[number][1]};
    const float len = std::sqrt(step[0] * step[0] + step[1] * step[1]);
    if (std::isfinite(len)) {
        if (!fresh && len > kWmLineStep) { step[0] *= kWmLineStep / len; step[1] *= kWmLineStep / len; }
        g_pm.off[number][0] += step[0];
        g_pm.off[number][1] += step[1];
    }
    if (g_pm.place[number] != place && !coming) {
        g_pm.place[number] = place;
        OLOG("online: map: player %d %s\n", g_pm.who[number] + 1, place == 0 ? "on their own" : ("number " + std::to_string(place) + " in the line").c_str());
    }
    const float at[3] = {t.pos[0] + g_pm.off[number][0], t.pos[1], t.pos[2] + g_pm.off[number][1]};
    for (int i = 0; i < 3; ++i) Memory::WriteFloat32(fig + kWmPos + 4 * i, at[i]);
    const float scale = t.speed[0] > 0.01f && t.speed[0] < 20.0f ? t.speed[0] : RdF(fig + kWmScale);
    for (int i = 0; i < 3; ++i) Memory::WriteFloat32(fig + kWmScale + 4 * i, scale);
    Memory::Write16(fig + kWmAngle + 2, static_cast<uint16_t>(static_cast<int16_t>(t.rot[1])));
    if (t.anim < 0x200 && Memory::Read32(mdl + kMdlAnm) != t.anim) {
        const uint32_t vt = Memory::Read32(mdl);
        const uint32_t setAnm = InRam(vt) ? Memory::Read32(vt + kMdlVtSetAnm) : 0;
        if (InRam(setAnm)) {
            GuestCall call;
            call.c->gpr[3] = mdl;
            call.c->gpr[4] = t.anim;
            call.c->fpr[1].d = t.animRate > 0.0f && t.animRate < 8.0f ? t.animRate : 1.0;
            call.c->fpr[2].d = 0.0;
            call.c->fpr[3].d = t.animFrame;
            call.Run(setAnm);
        }
    }
    {
        GuestCall size;
        size.c->gpr[3] = Memory::Read8(mdl + 338);
        size.Run(kWmFnSize);
        for (int i = 0; i < 3; ++i) Memory::WriteFloat32(fig + kWmSubSize + 4 * i, static_cast<float>(size.c->fpr[1].d));
    }
    {
        GuestCall calc;
        const uint32_t pos = calc.Scratch(0), ang = calc.Scratch(16), scl = calc.Scratch(24);
        for (int i = 0; i < 3; ++i) {
            Memory::WriteFloat32(pos + 4 * i, RdF(fig + kWmPos + 4 * i));
            Memory::Write16(ang + 2 * i, Memory::Read16(fig + kWmAngle + 2 * i));
            Memory::WriteFloat32(scl + 4 * i, RdF(fig + kWmScale + 4 * i));
        }
        calc.c->gpr[3] = mng;
        calc.c->gpr[4] = pos;
        calc.c->gpr[5] = ang;
        calc.c->gpr[6] = scl;
        calc.Run(kWmFnMngCalc);
    }
    {
        GuestCall play;
        play.c->gpr[3] = mng;
        play.Run(kFnMdlMngPlay);
    }
    const uint32_t table = Memory::Read32(fig + kWmSubShadow);
    if (InRam(table)) {
        const uint32_t row = table + 12u * Memory::Read8(mdl + 338);
        GuestCall shadow;
        shadow.c->gpr[3] = fig;
        shadow.c->fpr[1].d = RdF(table + 176);
        shadow.c->fpr[2].d = RdF(row + 36);
        shadow.c->fpr[3].d = RdF(row + 40);
        shadow.c->fpr[4].d = RdF(row + 44);
        shadow.Run(kWmFnShadow);
    }
    Memory::Write8(fig + kWmSubDrawn, 1);
    ctx->gpr[3] = 1;
}
REGISTER_NATIVE_FUNCTION_AS(0x808EB300, Online_PlainSubFigureExecute, "Online_PlainSubFigureExecute_808eb300");

// Shown while it is drawn, and only then.
extern "C" void Online_PlainMapPreDraw(CpuContext* ctx) {
    const uint32_t a = ctx->gpr[3];
    if (g.active && InRam(a) && Memory::Read16(a + 8) == 661) {
        const uint32_t number = Memory::Read32(a + kWmSubNumber);
        if (number < 4 && g_pm.posed[number] && g_pm.who[number] >= 0) {
            Memory::Write8(a + kWmShown, 1);
            func_800F2910(ctx);
            if (ctx->gpr[3] == 0) Memory::Write8(a + kWmShown, 0);   // (not drawn this frame: its draw will not put it back)
            return;
        }
    }
    func_800F2910(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x800F2910, Online_PlainMapPreDraw, "Online_PlainMapPreDraw_800f2910");

extern "C" void Online_PlainSubFigureDraw(CpuContext* ctx) {
    const uint32_t a = ctx->gpr[3];
    const uint32_t number = InRam(a) ? Memory::Read32(a + kWmSubNumber) : 4;
    const bool ours = g.active && number < 4 && g_pm.posed[number] && g_pm.figure[number] == a && InRam(g_pm.drawWith[number]);
    if (ours) Memory::Write32(a + kWmSubMng, g_pm.drawWith[number]);
    func_808EB6B0(ctx);
    if (ours) {
        Memory::Write32(a + kWmSubMng, g_pm.own[number]);
        Memory::Write8(a + kWmShown, 0);
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x808EB6B0, Online_PlainSubFigureDraw, "Online_PlainSubFigureDraw_808eb6b0");
#endif

} // namespace OnlineGame
