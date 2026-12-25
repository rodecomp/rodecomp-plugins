// Character category: real actors entered through the game's own stand-entry, skill and effect paths, so each
// provider's hooks run exactly as in play. RO_PREVIEW_SETTING selects the situation the edited setting changes. The
// replay connection drops every send, so the requests the game builds are answered here as a server would: walking,
// attacks, a new guild.
// Server-side files a client lacks (shared palettes, numbered hair, Lua tables) are samples: the game's own files under
// the names the provider asks for, only while its scene runs.
#include "CharacterDemo.h"
#include "CameraDemo.h"
#include "ChatDemo.h"
#include "Combat.h"
#include "LocalPlay.h"
#include "RoPlugin.h"

extern "C" {
#include "../ThirdParty/lua/src/lua.h"
#include "../ThirdParty/lua/src/lauxlib.h"
}

#include "Archive/PakRegistry.h"
#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/GameModeEnums.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Replay/Replay.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/ActorPickNode.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/Pc.h"
#include "Contents/CombatTypes.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Configuration/ServiceEnums.h"
#include "Contents/Effects/Core/EffectTypes.h"
#include "Contents/Guild/GuildMgr.h"
#include "Contents/Items/ItemId.h"
#include "Contents/Items/ItemType.h"
#include "Contents/Items/WeaponType.h"
#include "Contents/Jobs/JobId.h"
#include "Contents/Models/ModelActor.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/Skills/SkillInfo.h"
#include "Contents/Tables/MessageTable.h"
#include "Contents/World/World.h"
#include "Contents/World/WorldModelLoading.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/NoticeEnums.h"
#include "Network/Packets/PacketId.h"
#include "Render/Renderer.h"
#include "Resource/Bitmap/EmblemResource.h"
#include "Resource/MSGSTRINGID.h"
#include "Resource/Models/ModelResource.h"
#include "Resource/ResourceFailures.h"
#include "Resource/ResourceMgr.h"
#include "Script/LuaScript.h"
#include "UI/GameSettings/TalkType.h"
#include "UI/Items/UIItemCollectionWnd.h"
#include "UI/Text/UITextViewer.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <algorithm>
#include <cmath>
#include <climits>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>
#include <windows.h>

extern int g_hoverActorGid;
extern int g_followUpdateTick;
extern int g_followLostTick;

namespace {
  constexpr const char* kOwner = "PreviewScene";
  constexpr unsigned kFirst = 0x7f000041;    // up to 9 preview actors
  constexpr unsigned kMonster = 0x7f000001;  // preview::Spawn's
  constexpr int kGuild = 7700;
  constexpr int kPoring = 1002;
  constexpr int kReturnToken = 7621;  // Token of Siegfried, what CGameMode::HasResurrectionItem looks for
  // Ids no official client uses, for the samples.
  constexpr int kSampleShield = 29999, kSampleJob = 4400, kSampleHomun = 6060, kFarHomun = 6500;
  constexpr int kSampleHomunSkill = 8100, kSampleMercSkill = 8300, kSampleSupportSkill = 7990;

  char g_setting[40];
  bool g_serving;  // a Character or Camera scene: the player's own clicks walk and fight
  bool g_inPlace;  // HoldPlace
  unsigned g_lastElapsed, g_next, g_step;
  DWORD g_lastMove, g_lastAttack, g_lastLine;

  bool Is(const char* plugin, const char* name) { return std::strcmp(plugin, name) == 0; }
  bool Edited(const char* key) { return std::strcmp(g_setting, key) == 0; }
  bool EditedAny(std::initializer_list<const char*> keys) {
    return std::any_of(keys.begin(), keys.end(), Edited);
  }

  int Width() { return g_renderer->viewport.width; }
  int Height() { return g_renderer->viewport.height; }

  // ---- actors ----
  struct Look {
    short job, head = 1, headPalette = 0, bodyPalette = 0;
    int weapon = 0, shield = 0;
    unsigned char sex = 1;
    int effectState = 0;
    short font = 0;
    int direction = 4;
    int guild = 0;
    short outfit = 0;
  };

  struct Cell {
    int x, y;
  };
  // From the cell the player starts on.
  Cell At(int dx, int dy) {
    const auto& header = Replay::Instance().header;
    return {static_cast<int>(header.cellX) + dx, static_cast<int>(header.cellY) + dy};
  }

  struct Position {
    unsigned char bytes[3];
    Position(Cell c, int direction)
        : bytes{static_cast<unsigned char>(c.x >> 2), static_cast<unsigned char>(((c.x & 3) << 6) | (c.y >> 4)),
                static_cast<unsigned char>(((c.y & 15) << 4) | direction)} {}
  };

  CGameActor* Actor(CGameMode& mode, unsigned aid) { return mode.scene->GetGameActorByAID(aid); }

  void Remove(CGameMode& mode, unsigned aid) {
    if (CGameActor* actor = Actor(mode, aid)) actor->SendMsg(nullptr, AM_OUTOFSIGHT, 0, 0, 0, 0, 0, 0);
  }

  // A repeated stand entry keeps the old sprites, so a look change re-enters the actor.
  void Player(CGameMode& mode, unsigned aid, int dx, int dy, const Look& look, const char* name, int speed = 150) {
    Remove(mode, aid);
    const Position pos(At(dx, dy), look.direction);
    const long long weapon = static_cast<unsigned>(look.weapon) | (static_cast<long long>(look.shield) << 32);
    mode.SpawnStateActor(PC_TYPE, aid, aid, static_cast<short>(speed), 0, 0, look.effectState, look.job, look.head, weapon, 0, 0, 0,
                         look.headPalette, look.bodyPalette, 0, 0, look.guild, look.guild ? 1 : 0, 0, 0, 0, look.sex, pos.bytes, 5, 5,
                         PCSTATE_STAND, 1, look.font, 100, 100, 0, name, look.outfit ? look.outfit : look.job);  // the body's job
    // The server's answer to the name request: without it the game shows no name under the mouse.
    mode.nameCard.Set(aid, name, "", "", "", "", "", 0);
    // The entry carries no shield: a server sends it as a sprite change.
    if (CGameActor* actor = look.shield ? Actor(mode, aid) : nullptr) actor->SetSprShield(look.shield);
  }

  void Npc(CGameMode& mode, unsigned char type, unsigned aid, int dx, int dy, short job, const char* name,
           unsigned char state = PCSTATE_STAND) {
    Remove(mode, aid);
    const Position pos(At(dx, dy), 4);
    mode.SpawnStateActor(type, aid, 0, 150, 0, 0, 0, job, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, pos.bytes, 1, 1, state, 1, 0,
                         100, 100, 0, name, 0);
  }

  void Say(CGameMode& mode, unsigned aid, const char* text) {
    CGameActor* actor = aid == g_session.m_aid ? mode.scene->player : Actor(mode, aid);
    if (actor) actor->SendMsg(nullptr, AM_CHAT, reinterpret_cast<std::intptr_t>(text), 0, 0, 0, 0, 0);
  }

  // ZC_NOTIFY_MOVE / ZC_NOTIFY_PLAYERMOVE from where the actor stands.
  void Walk(CGameMode& mode, CGameActor& actor, int x, int y) {
    int column, row, subColumn, subRow;
    mode.WorldSubcell(actor.placement.position.x, actor.placement.position.z, column, row, subColumn, subRow);
    const int route[] = {static_cast<int>(g_session.GetServerTime()), column, row, subColumn, subRow, x, y};
    actor.SendMsg(nullptr, AM_MOVE, reinterpret_cast<std::intptr_t>(route), 0, 0, 0, 0, 0);
  }

  void Hit(CGameMode& mode, unsigned source, unsigned target, int damage, int motion = 480) {
    mode.ReceiveActorAction(source, target, g_session.GetServerTime(), motion, 288, damage, 1, DMG_NORMAL, 0, 0);
  }

  // The `index`-th stop, `stride` cells apart, on a square round the start.
  Cell Ring(unsigned index, int radius, int stride) {
    const int side = radius * 2, at = static_cast<int>(index * stride % (side * 4)), along = at % side;
    switch (at / side) {
    case 0: return At(-radius + along, radius);
    case 1: return At(radius, radius - along);
    case 2: return At(radius - along, -radius);
    default: return At(-radius, -radius + along);
    }
  }

  void Leg(CGameMode& mode, unsigned aid, unsigned index, int radius, int stride) {
    if (CGameActor* actor = Actor(mode, aid)) {
      const Cell to = Ring(index, radius, stride);
      Walk(mode, *actor, to.x, to.y);
    }
  }

  // The mouse left on an actor, whose name the game then shows.
  void Point(CGameMode& mode, unsigned aid) {
    const CGameActor* actor = Actor(mode, aid);
    if (!actor) return;
    g_mouse.active = 1;
    g_mouse.pendingX = actor->render.screenX;
    g_mouse.pendingY = actor->render.screenY - static_cast<int>(g_renderer->viewport.uiScaleY * 20);
  }

  // ---- windows ----
  void Center(UIWindow* window, int dx = 0, int dy = 0) {
    if (!window) return;
    window->Show(1);
    window->Move((std::max)(0, (Width() - window->geometry.width) / 2 + dx), (std::max)(0, (Height() - window->geometry.height) / 2 + dy));
  }

  // One line per request the game made, a few a second at most.
  void Report(const char* what, DWORD& last) {
    const DWORD now = timeGetTime();
    const DWORD since = last ? now - last : 0;
    last = now;
    if (g_inPlace || !since || since > 5000 || now - g_lastLine < 300 || preview::UserInControl()) return;
    g_lastLine = now;
    char line[80];
    std::snprintf(line, sizeof(line), "%s %lu ms after the last one", what, since);
    preview::ChatNotice(line);
  }

  // ---- the server's side ----
  int (CGameMode::*g_sendMsg)(int, int, int, int, int);
  struct Server : CGameMode {
    int SendMsgDetour(int event, int a, int b, int c, int d) {
      if (!g_serving || g_modeMgr.GetGameMode() != this || !scene || !scene->player) return (this->*g_sendMsg)(event, a, b, c, d);
      switch (event) {
      case MM_REQUEST_MOVE:
        if (!isPlayerDead && scene->player->render.state != ST_DEAD) {
          Report("Move request", g_lastMove);
          if (!g_inPlace) Walk(*this, *scene->player, a, b);
        }
        return 0;
      case MM_REQUEST_ACT:
        if (a != REQUEST_ACTION_ATTACK && a != REQUEST_ACTION_ATTACK_REPEAT) break;
        if (Actor(*this, static_cast<unsigned>(b))) {
          Report("Attack request", g_lastAttack);
          Hit(*this, g_session.m_aid, static_cast<unsigned>(b), 124, 70);  // the fastest attack speed, 193
        }
        return 0;
      case MM_USE_SKILL:
        if (a != kSampleSupportSkill) break;
        preview::ChatNotice("The skill was cast on Mira.");
        ReceiveSkillUse(AL_HEAL, 10, g_session.m_aid, static_cast<unsigned>(b), true);
        return 0;
      // The death menu's buttons: they would leave the scene.
      case MM_REBIRTH:
      case MM_RESTART:
      case MM_QUIT_GAME:
        return 0;
      }
      return (this->*g_sendMsg)(event, a, b, c, d);
    }
  };

  bool g_guildAsked;
  bool (CConnection::*g_send)(int, const void*);
  struct Requests : CConnection {
    bool SendDetour(int bytes, const void* data) {
      std::uint16_t type = 0;
      if (g_guildAsked && bytes >= 2) std::memcpy(&type, data, sizeof(type));
      const bool sent = (this->*g_send)(bytes, data);
      if (type == ID_CZ_REQ_MAKE_GUILD) {
        // What ZC_RESULT_MAKE_GUILD prints for a new guild; its handler is inlined in the game's packet switch.
        g_windowMgr.SendNotice(UIM_PUSHINTOCHATHISTORY, reinterpret_cast<std::intptr_t>(LookupMessage(MSI_GUILD_MAKE_SUCCESS)), 0xFFFF00, 4, 0, 0);
      }
      return sent;
    }
  };

  // The party question waits in a loop of its own: show the same box without waiting.
  bool g_asking, g_asked;
  decltype(&UIWindowMgr::Confirm) g_confirm;
  struct Questions : UIWindowMgr {
    int ConfirmDetour(const char* text, int type, int accept, int replace, int timeout, const char* caption, int width, int height,
                      unsigned char protect) {
      if (!g_asking) return (this->*g_confirm)(text, type, accept, replace, timeout, caption, width, height, protect);
      if (!g_asked) this->AddMessageBox(text, type, false, 0, 0, caption, width, height, nullptr, false);
      g_asked = true;
      return ID_NO;
    }
  };

  bool g_shift;  // HoldShift
  decltype(&::GetAsyncKeyState) g_keyState;
  SHORT WINAPI KeyState(int key) {
    return g_shift && key == VK_SHIFT && !preview::UserInControl() ? static_cast<SHORT>(0x8000) : g_keyState(key);
  }

  // ---- sample files ----
  struct Sample {
    const char* wanted;
    const char* file;
  };
  constexpr Sample kSamples[] = {
    {"palette\\몸\\body_남_2.pal", "data\\palette\\몸\\기사_남_3.pal"},
    {"palette\\몸\\body_여_2.pal", "data\\palette\\몸\\프리스트_여_3.pal"},
    {"palette\\몸\\body_2.pal", "data\\palette\\몸\\위저드_남_3.pal"},
    {"palette\\머리\\head_남_3.pal", "data\\palette\\머리\\머리11_남_4.pal"},
    {"palette\\머리\\head_여_3.pal", "data\\palette\\머리\\머리11_여_7.pal"},
    {"palette\\머리\\head_3.pal", "data\\palette\\머리\\머리11_남_1.pal"},
    {"palette\\도람족\\머리\\head_남_3.pal", "data\\palette\\도람족\\머리\\머리1_남_6.pal"},
    {"palette\\도람족\\머리\\head_3.pal", "data\\palette\\도람족\\머리\\머리1_남_8.pal"},
    {"머리통\\남\\100_남.spr", "data\\sprite\\인간족\\머리통\\남\\25_남.spr"},
    {"머리통\\남\\100_남.act", "data\\sprite\\인간족\\머리통\\남\\25_남.act"},
    {"palette\\머리\\머리100_남_3.pal", "data\\palette\\머리\\머리25_남_3.pal"},
  };
  bool g_samples;
  const char* SampleOf(const char* path) {
    if (!g_samples || !path) return nullptr;
    const std::size_t length = std::strlen(path);
    for (const Sample& sample : kSamples) {
      const std::size_t size = std::strlen(sample.wanted);
      if (length >= size && !std::strcmp(path + length - size, sample.wanted)) return sample.file;
    }
    return nullptr;
  }
  // "...\costume_<n>\<job>_<sex>_<n>.<ext>" with the game's own costume number, 1. Empty for any other path.
  std::string StockCostume(const char* path) {
    constexpr char kFolder[] = "\\costume_";
    const char* folder = g_samples && path ? std::strstr(path, kFolder) : nullptr;
    if (!folder) return {};
    const char* number = folder + sizeof(kFolder) - 1;
    const char* end = std::strchr(number, '\\');
    if (!end || end == number) return {};
    const std::string suffix = '_' + std::string(number, end) + '.';
    std::string stock = std::string(path, number) + '1' + end;
    const std::size_t at = stock.rfind(suffix);
    if (suffix == "_1." || at == std::string::npos) return {};
    return stock.replace(at, suffix.size(), "_1.");
  }
  decltype(&PakRegistry::Read) g_read;
  decltype(&PakRegistry::Exists) g_exists;
  struct Files : PakRegistry {
    void* ReadDetour(const char* path, std::uint32_t* size, bool option) {
      if (const char* sample = SampleOf(path)) return (this->*g_read)(sample, size, option);
      // An outfit of the user's own that this client has files for shows those.
      const std::string stock = StockCostume(path);
      const bool missing = !stock.empty() && !(this->*g_exists)(path, false);
      return (this->*g_read)(missing ? stock.c_str() : path, size, option);
    }
    bool ExistsDetour(const char* path, bool looseOnly) const {
      if (const char* sample = SampleOf(path)) return (this->*g_exists)(sample, looseOnly);
      const std::string stock = StockCostume(path);
      return (this->*g_exists)(path, looseOnly) || (!stock.empty() && (this->*g_exists)(stock.c_str(), looseOnly));
    }
  };

  // The guild's emblem, which the server would send: one of the game's clan emblems.
  bool (CEmblemRes::*g_loadEmblem)(const char*);
  struct Emblem : CEmblemRes {
    bool LoadDetour(const char* name) {
      char guild[16];
      std::snprintf(guild, sizeof(guild), "_%d_", kGuild);
      if (!name || !std::strstr(name, guild)) return (this->*g_loadEmblem)(name);
      std::uint32_t size = 0;
      void* image = g_pakRegistry.Read("data\\texture\\유저인터페이스\\clan_system\\clan_emblem01.bmp", &size);
      const bool loaded = image && this->gif.Decode("_emblem.bmp", image, static_cast<int>(size), true);
      if (image) g_pakRegistry.Free(image);
      return loaded;
    }
  };

  lua_State* Lua() { return g_session.m_hotkeyScript ? g_session.m_hotkeyScript->GetState() : nullptr; }
  void RunLua(const char* text) {
    lua_State* state = Lua();
    if (!state) return;
    if (luaL_loadbuffer(state, text, std::strlen(text), "preview") || lua_pcall(state, 0, 0, 0)) lua_pop(state, 1);
  }

  // What a server's Lua files define. PreviewSaved keeps what the names held, for RestoreLua.
  const char* g_undoLua;
  void SampleLua(const char* define, const char* undo) {
    if (g_undoLua) return;
    RunLua(define);
    g_undoLua = undo;
  }
  constexpr char kShieldLua[] =
    "Max_Shield = 6 "
    "function GetShieldID(id) if id == 29999 then return 5 end return 0 end "
    "function ReqShieldName(id) return '_28902_방패' end "
    "function ValidateShieldID(id, job) return true end";
  constexpr char kShieldUndo[] = "Max_Shield, GetShieldID, ReqShieldName, ValidateShieldID = nil, nil, nil, nil";
  constexpr char kJobLua[] =
    "PCPaths = { [4400] = '산타' } PCImfs = { [4400] = '결혼' } PCHands = { [4400] = 'winter_guard' } "
    "PCNames = { [4400] = 'Winter Guard' } PCNames_M = PCNames PCNames_F = PCNames";
  constexpr char kJobUndo[] = "PCPaths, PCImfs, PCHands, PCNames, PCNames_M, PCNames_F = nil, nil, nil, nil, nil, nil";
  constexpr char kHomunLua[] =
    "PreviewSaved = ReqJobName "
    "function ReqJobName(id) if id == 6060 then return 'MER_EIRA' elseif id == 6500 then return 'MER_BAYERI' end return PreviewSaved(id) end";
  constexpr char kHomunUndo[] = "ReqJobName, PreviewSaved = PreviewSaved, nil";
  constexpr char kSkillLua[] =
    "function IsHomunSkill(id) if id == 8100 or (id >= 8000 and id < 8061) then return 1 end return 0 end "
    "function IsMercenarySkill(id) if id == 8300 or (id >= 8200 and id < 8242) then return 1 end return 0 end "
    "function IsPlayerSkill(id) if id == 7990 or id == 28 then return 1 end return 0 end";
  constexpr char kSkillUndo[] = "IsHomunSkill, IsMercenarySkill, IsPlayerSkill = nil, nil, nil";

  // ---- what a scene changed in the session, taken back before the next one ----
  bool g_party, g_skills, g_gmListed;
  int g_savedLeader;
  int g_savedRange;  // 0: not changed
  std::vector<const char*> g_savedPalettes;
  struct JobEntry {
    const char *body, *shield, *imf, *hand, *name;
  } g_job;
  bool g_jobSaved;
  constexpr int kJobIndex = kSampleJob - 3950;

  void SaveJob() {
    if (g_jobSaved) return;
    g_jobSaved = true;
    g_job = {g_session.m_bodyJobNames[kJobIndex], g_session.m_shieldJobNames[kJobIndex], g_session.m_imfNames[kJobIndex],
             g_session.m_jobSpriteNames[kJobIndex], g_session.m_jobNameTable[kSampleJob]};
  }

  void ListGm(bool on) {
    const auto found = std::find(g_monsterJobs.begin(), g_monsterJobs.end(), static_cast<int>(kFirst));
    if (on && found == g_monsterJobs.end()) g_monsterJobs.push_back(static_cast<int>(kFirst));
    else if (!on && found != g_monsterJobs.end()) g_monsterJobs.erase(found);
    g_gmListed = on;
  }

  void Undo() {
    if (g_undoLua) RunLua(g_undoLua);
    g_undoLua = nullptr;
    if (g_jobSaved) {  // the plugin's own strings are gone with it
      g_session.m_bodyJobNames[kJobIndex] = g_job.body;
      g_session.m_shieldJobNames[kJobIndex] = g_job.shield;
      g_session.m_imfNames[kJobIndex] = g_job.imf;
      g_session.m_jobSpriteNames[kJobIndex] = g_job.hand;
      g_session.m_jobNameTable[kSampleJob] = g_job.name;
      g_session.m_jobNameTableMan.erase(kSampleJob);
      g_session.m_jobNameTableWoman.erase(kSampleJob);
      g_jobSaved = false;
    }
    if (g_party) {
      g_session.m_partyMembers.clear();
      g_session.partyLeader = g_savedLeader;
      g_party = false;
    }
    if (g_skills) {
      for (auto* list : {&g_session.m_homunSkills, &g_session.m_mercSkills}) list->clear();
      for (int slot = 0; slot < 4; ++slot) g_session.m_shortcutSlots[slot] = g_session.m_normalItemSlots[slot] = NormalItemSlot{};
      g_skills = false;
    }
    if (g_savedRange) g_session.attackRange = g_savedRange;
    g_savedRange = 0;
    if (!g_savedPalettes.empty()) g_session.m_palJobNames.swap(g_savedPalettes);
    g_savedPalettes.clear();
    if (g_gmListed) ListGm(false);
    if (g_guildMgr) g_guildMgr->m_guilds.erase(kGuild);
    g_hoverActorGid = g_followUpdateTick = g_followLostTick = 0;
    g_guildAsked = g_asking = g_asked = g_shift = g_samples = false;
  }

  // ---- scenes: each returns the ms until its next step, 0 for every frame ----

  void Appearance(CGameMode& mode) {
    const bool head = EditedAny({"HeadPalettes", "DoramHeadPalettes"});
    const bool hair = EditedAny({"Allow65kHairs", "MaxHairStyle"});
    if (Edited("ExtraOutfits")) {
      Player(mode, kFirst, -2, 2, {.job = JT_RUNE_KNIGHT_H, .head = 5}, "Outfit 0");
      Player(mode, kFirst + 1, 2, 2, {.job = JT_RUNE_KNIGHT_H, .head = 5, .outfit = 4440}, "Outfit 4440");
      Say(mode, kFirst, "No outfit");
      Say(mode, kFirst + 1, "Outfit 4440");
    } else if (hair) {
      Player(mode, kFirst, -2, 2, {.job = JT_KNIGHT, .head = 5, .headPalette = 3}, "Hair 5");
      Player(mode, kFirst + 1, 2, 2, {.job = JT_KNIGHT, .head = 100, .headPalette = 3}, "Hair 100");
      Say(mode, kFirst, "Hair 5");
      Say(mode, kFirst + 1, "Hair 100");
    } else if (Edited("DoramHeadPalettes")) {
      for (int i = 0; i < 3; ++i)
        Player(mode, kFirst + i, -5 + i * 3 + (i > 1), 2, {.job = JT_DO_SUMMONER, .head = static_cast<short>(2 + i * 2), .headPalette = 3}, "Doram");
    } else {
      // Four jobs and hair styles with the same colour number. The game reads clothes colours below 2 as none.
      constexpr short kJobs[] = {JT_KNIGHT, JT_PRIEST, JT_WIZARD, JT_HUNTER};
      // Styles whose hair uses the same palette entries (40 to 47 and 62) as the sample files, made for style 11.
      constexpr short kHeads[] = {12, 11, 21, 3};
      const bool body = Edited("BodyPalettes");
      for (int i = 0; i < 4; ++i) {
        Player(mode, kFirst + i, -5 + i * 3 + (i > 1), 2,
               {.job = kJobs[i], .head = kHeads[i], .headPalette = static_cast<short>(body ? 0 : 3),
                .bodyPalette = static_cast<short>(head ? 0 : 2), .sex = static_cast<unsigned char>(i % 2 ? 0 : 1)}, "Palette");
      }
    }
  }

  // The game draws a shield in the battle stance and in attacks only.
  void Guard(CGameMode& mode, int count) {
    for (int i = 0; i < count; ++i)
      if (CGameActor* actor = Actor(mode, kFirst + i)) actor->SetState(ST_ATTACKWAIT, 1);
  }

  // Shields of the game's files, and the type the sample Lua adds; from behind the body covers the shield.
  void Shields(CGameMode& mode) {
    SampleLua(kShieldLua, kShieldUndo);
    constexpr int kFacing[] = {4, 6, 0, 1};
    constexpr int kShields[] = {28901, 28942, 28901, 28942};
    if (Edited("ShieldOnTop")) {
      for (int i = 0; i < 4; ++i)
        Player(mode, kFirst + i, -5 + i * 3 + (i > 1), 2, {.job = JT_CRUSADER, .head = 5, .shield = kShields[i], .direction = kFacing[i]}, "Shield");
      Guard(mode, 4);
      return;
    }
    Player(mode, kFirst, -2, 2, {.job = JT_CRUSADER, .head = 5, .shield = 28901}, "Game");
    Player(mode, kFirst + 1, 2, 2, {.job = JT_CRUSADER, .head = 5, .shield = kSampleShield}, "Lua");
    Guard(mode, 2);
    Say(mode, kFirst, "The game's shield");
    Say(mode, kFirst + 1, "Shield from ShieldTable");
  }

  void Jobs(CGameMode& mode) {
    if (!g_step) {
      SaveJob();
      SampleLua(kJobLua, kJobUndo);
      g_session.InitJobNameTable();
    }
    const bool failures = Edited("HideLoadFailures");
    if (failures) {
      if (!g_step) preview::ShowChat();
      // The game reports each missing file once.
      std::erase_if(g_resourceFailures.m_reported, [](const std::string& name) { return name.find("winter_guard") != std::string::npos; });
    }
    Player(mode, kFirst, -2, 2, {.job = JT_KNIGHT, .head = 5}, "Knight");
    Player(mode, kFirst + 1, 2, 2, {.job = kSampleJob, .head = 5}, "Job 4400");
    if (failures) {
      preview::ChatNotice("The Winter Guard draws a sword whose sprite files are missing:");
      // As a weapon change from the server: a player's entry looks first whether the files exist.
      if (CGameActor* guard = Actor(mode, kFirst + 1)) guard->SetSprWeapon(W_1HSWORD);
    }
    char text[96];
    std::snprintf(text, sizeof(text), "Job 4400 : %s", g_session.GetJobName(kSampleJob, 1));
    Say(mode, kFirst, "Job 7 : Knight");
    Say(mode, kFirst + 1, text);
  }

  void Homunculi(CGameMode& mode) {
    if (!g_step) {
      SampleLua(kHomunLua, kHomunUndo);
      g_session.InitJobNameTable();
    }
    constexpr int kIds[] = {JT_MER_LIF, kSampleHomun, kFarHomun};
    for (int i = 0; i < 3; ++i) {
      char text[96];
      std::snprintf(text, sizeof(text), "%d : %s", kIds[i], g_session.GetJobName(static_cast<unsigned>(kIds[i]), -1));
      Npc(mode, NPC_HO_TYPE, kFirst + i, -6 + i * 4, 2, static_cast<short>(kIds[i]), "Homunculus");
      Say(mode, kFirst + i, text);
    }
  }

  void Learn(std::list<CSkillInfo>& list, int slot, int id, const char* name) {
    CSkillInfo skill;
    skill.id = id;
    skill.type = SKILLTYPE_TOME;
    skill.level = skill.maxLevel = 5;
    skill.spCost = skill.upgradable = skill.range = skill.treePosition = skill.canPlanLevel = 0;
    skill.name = name;
    list.push_back(skill);
    const NormalItemSlot shortcut{1, static_cast<std::uint32_t>(id), 5};
    g_session.m_shortcutSlots[slot] = shortcut;
    g_session.m_normalItemSlots[slot] = shortcut;
  }

  unsigned Companions(CGameMode& mode) {
    if (!g_step) {
      SampleLua(kSkillLua, kSkillUndo);
      preview::ShowChat();
      if (!Edited("PlayerSkills")) {
        g_skills = true;
        if (!Edited("MercenarySkills")) {
          Learn(g_session.m_homunSkills, 0, HLIF_HEAL, "HLIF_HEAL");
          Learn(g_session.m_homunSkills, 1, kSampleHomunSkill, "HFLI_MOON");
          Npc(mode, NPC_HO_TYPE, kFirst, -2, 2, JT_MER_LIF, "Lif");
          preview::ChatNotice("Slot 1: the game's homunculus skill. Slot 2: skill 8100, added in SkillType.");
        }
        if (!Edited("HomunSkills")) {
          Learn(g_session.m_mercSkills, 2, MERCENARY_BEGIN + 1, "MS_BASH");
          Learn(g_session.m_mercSkills, 3, kSampleMercSkill, "MA_DOUBLE");
          preview::ChatNotice("Slot 3: the game's mercenary skill. Slot 4: skill 8300, added in SkillType.");
        }
        if (auto* bar = g_windowMgr.EnsureWindow(WID_SHORTCUTWND)) {
          Center(bar, 0, -Height() / 4);
          bar->SendMsg(nullptr, UM_REFRESHITEM, 0, 0, 0, 0);
          bar->Invalidate();
        }
      } else {
        Player(mode, kFirst, 1, 0, {.job = JT_PRIEST, .head = 9, .sex = 0}, "Mira");
      }
    }
    if (!Edited("PlayerSkills")) return UINT_MAX;
    // A click on an ally with the added skill in hand: the game only targets allies with a support skill.
    preview::ChatNotice("Clicking Mira with skill 7990, added in SkillType:");
    CGameActor* mira = Actor(mode, kFirst);
    if (!mira || preview::UserInControl()) return 2500;
    ActorPickInfo pick{};
    pick.accountId = kFirst;
    pick.job = JT_PRIEST;
    mode.skillUseType = SUT_TO_CHARACTER;
    mode.skillId = kSampleSupportSkill;
    mode.skillUseLevel = 5;
    const int button = g_mouse.buttons[0];
    g_mouse.buttons[0] = MOUSE_BUTTON_PRESSED;
    int handled = MOUSE_INPUT_UNHANDLED;
    mode.ProcessActorPick(handled, &pick, mira);
    g_mouse.buttons[0] = button;
    mode.skillUseType = SUT_NOSKILL;
    return 2500;
  }

  // One character per @font value. An edited colour has its character alone in front, speaking and pointed at.
  unsigned Names(CGameMode& mode) {
    int only = 0;
    if (!std::strncmp(g_setting, "Font", 4)) only = g_setting[4] - '0';
    if (!g_step) {
      for (int i = 1; i <= 9; ++i) {
        if (only && i != only) continue;
        // The middle row stands between the others' columns, so no one covers another's bubble or name.
        const int row = (i - 1) / 3, column = -6 + (i - 1) % 3 * 5 + row % 2 * 3;
        char name[16];
        std::snprintf(name, sizeof(name), "Font %d", i);
        Player(mode, kFirst + i - 1, only ? 2 : column, only ? 0 : 6 - row * 5,
               {.job = JT_NOVICE, .head = static_cast<short>(i), .sex = static_cast<unsigned char>(i % 2), .font = static_cast<short>(i)}, name);
      }
    }
    if (g_step % 60 == 0) {
      for (int i = 1; i <= 9; ++i) {
        char text[48];
        std::snprintf(text, sizeof(text), "Font %d : Hello!", i);
        Say(mode, kFirst + i - 1, text);
      }
    }
    // From font 8 on: free floor below its name, and a default colour that is not the game's white, as font 7's is.
    if (!preview::UserInControl()) Point(mode, kFirst + (only ? only - 1 : (g_step / 20 + 7) % 9));
    return 50;
  }

  // ---- CharacterTweaks ----

  // The held left button with the cursor going round the player: a walk request each time the game allows one.
  void HoldWalk(CGameMode& mode, unsigned elapsed) {
    if (preview::UserInControl()) return;
    const float turn = elapsed / 2600.0f * 6.2832f;
    const int x = g_mouse.x, y = g_mouse.y, left = g_mouse.buttons[0], right = g_mouse.buttons[1];
    g_mouse.x = Width() / 2 + static_cast<int>(std::cos(turn) * Width() * 0.2f);
    g_mouse.y = Height() / 2 + static_cast<int>(std::sin(turn) * Height() * 0.2f);
    g_mouse.buttons[0] = MOUSE_BUTTON_HELD;
    g_mouse.buttons[1] = MOUSE_BUTTON_IDLE;
    mode.isAutoMoveClickOn = 1;
    mode.ProcessGroundClick(MOUSE_INPUT_UNHANDLED);
    g_mouse.x = x;
    g_mouse.y = y;
    g_mouse.buttons[0] = left;
    g_mouse.buttons[1] = right;
  }

  void Command(CGameMode& mode, const char* text) {
    preview::ChatNotice(text);
    std::string parts[3];
    int type;
    g_session.GetTalkType(text, &type, parts);
    if (type == TT_UNKNOWN) mode.ExecuteTalkType(type, parts);
  }

  // Shift + right-click on the leader.
  void Follow(CGameMode& mode) {
    CGameActor* leader = Actor(mode, kFirst);
    if (!leader) return;
    ActorPickInfo pick{};
    pick.accountId = kFirst;
    pick.job = JT_KNIGHT;
    const int left = g_mouse.buttons[0], right = g_mouse.buttons[1];
    g_mouse.buttons[0] = MOUSE_BUTTON_IDLE;
    g_mouse.buttons[1] = MOUSE_BUTTON_PRESSED;
    g_shift = true;
    int handled = MOUSE_INPUT_UNHANDLED;
    mode.ProcessActorPick(handled, &pick, leader);
    g_shift = false;
    g_mouse.buttons[0] = left;
    g_mouse.buttons[1] = right;
  }

  unsigned Following(CGameMode& mode) {
    constexpr unsigned kLeg = 280;
    if (!g_step) {
      const Cell start = Ring(0, 4, 2), origin = At(0, 0);
      Player(mode, kFirst, start.x - origin.x, start.y - origin.y, {.job = JT_KNIGHT, .head = 5}, "Leader", 140);
    }
    if (g_step % 40 == 0 && !preview::UserInControl()) {
      preview::ChatNotice("Shift + right-click on the knight");
      Follow(mode);
      preview::ChatNotice(g_hoverActorGid ? "Following the knight" : "Not following");
    }
    Leg(mode, kFirst, g_step + 1, 4, 2);
    return kLeg;
  }

  // The knight leaves: is it followed after a second, and after twelve? The clock skips the eleven between.
  unsigned Losing(CGameMode& mode) {
    const Look knight{.job = JT_KNIGHT, .head = 5};
    static int followed;
    if (preview::UserInControl()) {  // the knight stays, for the user to follow
      if (!Actor(mode, kFirst)) Player(mode, kFirst, 4, 3, knight, "Leader");
      return 200;
    }
    switch (g_step % 6) {
    case 0:
      Player(mode, kFirst, 4, 3, knight, "Leader");
      Follow(mode);
      return 300;
    case 1:
      Remove(mode, kFirst);
      preview::ChatNotice("The knight is gone...");
      return 900;
    case 2:
      preview::ChatNotice(g_hoverActorGid ? "After 1 second: still followed" : "After 1 second: no longer followed");
      // A scene runs inside CGameMode::Update, where the plugin has shifted the tick: a new one counts from the next frame.
      followed = g_hoverActorGid;
      if (followed) g_followLostTick = static_cast<int>(timeGetTime()) - 11000;
      g_hoverActorGid = 0;
      return 0;
    case 3:
      g_hoverActorGid = followed;
      return 300;
    case 4:
      preview::ChatNotice(g_hoverActorGid ? "After 12 seconds: still followed" : "After 12 seconds: no longer followed");
      Player(mode, kFirst, -5, 4, knight, "Leader");
      return 2200;
    default:
      return 100;
    }
  }

  // The death menu in a town, then in a castle, with a Token of Siegfried in the bag.
  unsigned Death(CGameMode& mode) {
    CPlayer& player = *mode.scene->player;
    if (!g_step) {
      ITEM_INFO& token = g_session.m_inventoryItems.emplace_back();
      token.itemIndex = 2;
      token.identified = 1;
      token.quantity = 1;
      token.SetItemId(kReturnToken);
      player.SendMsg(nullptr, AM_DEAD, 0, 0, 0, 0, 0, 0);
      mode.isPlayerDead = 1;
    }
    const bool castle = g_step % 2 != 0;
    mode.scene->isSiegeMode = castle;
    preview::ChatNotice(castle ? "You died in a guild castle." : "You died in a field.");
    g_windowMgr.CloseWindow(WID_ESCOPTIONWND);
    Center(g_windowMgr.EnsureWindow(WID_ESCOPTIONWND), 0, -60);
    return 1700;
  }

  // A stretch of Prontera's wall between the camera and the player.
  void Wall(CGameMode& mode) {
    auto* resource = static_cast<C3dModelRes*>(ResourceMgr::Instance().Load("프론테라\\시계탑벽.rsm"));
    if (!resource || resource->major != 1 || resource->nodes.empty()) return;
    const vector3d& player = mode.scene->player->placement.position;
    C3dActor* wall = new C3dActorV1;
    wall->SetSpeed(1.0f);
    wall->playback = 0;
    // The game looks for models up to 16 units before the player.
    wall->SetPosition(vector3d{player.x, player.y, player.z - 24.0f});
    wall->SetRotation(vector3d{0.0f, 0.0f, 0.0f});
    wall->SetScale(vector3d{1.0f, 1.0f, 1.0f});
    wall->commandMode = 0;
    wall->Assign(*resource);
    wall->occlusionEnabled = 0;
    wall->Prepare(&g_worldLightDirection.x, &g_worldDiffuse.x, &g_worldAmbient.x);
    // As a model of the map: the world owns it, and the tree's boxes reach its top, where the game looks for models
    // that hide the player.
    CWorld& world = *mode.scene;
    world.models.push_back(wall);
    ++world.published;
    world.spatial.InsertModel(wall, 0);
    world.spatial.RefreshBounds(0);
  }

  // The palette names of a service outside Korea, built by the game's own function, which the plugin hooks. It fills
  // every other name table too: those are put back.
  void ForeignPalettes() {
    CSession& s = g_session;
    std::vector<const char*>* const tables[] = {
      &s.m_bodyJobNames,       &s.m_imfNames,             &s.m_sexNames,       &s.m_humanMaleHeadNames, &s.m_humanFemaleHeadNames,
      &s.m_doramMaleHeadNames, &s.m_doramFemaleHeadNames, &s.m_accessoryNames, &s.m_shieldJobNames,     &s.m_femaleSuffixNames,
      &s.m_weaponNames,        &s.m_robeNames,            &s.m_jobKeyNames};
    std::vector<const char*> saved[std::size(tables)];
    for (std::size_t i = 0; i < std::size(tables); ++i) saved[i].swap(*tables[i]);
    if (g_savedPalettes.empty()) g_savedPalettes = s.m_palJobNames;
    const int service = g_serviceType;
    g_serviceType = ServiceAmerica;
    s.InitResourceNameTables();
    g_serviceType = service;
    for (std::size_t i = 0; i < std::size(tables); ++i) saved[i].swap(*tables[i]);
  }

  bool WalkScene() { return EditedAny({"WalkDelay", "WalkDelayCommand"}); }

  unsigned Tweaks(CGameMode& mode) {
    CWorld& world = *mode.scene;
    if (EditedAny({"WalkDelay", "WalkDelayCommand", "QuickSwitchDelay", "NoAutoFollow", "AutoFollowDelay", "AutoFollowStopDelay",
                   "AllowPartyLeaderLeave", "AllowGuildInClan", "SkipFriendCheck", "SkipGuildCheck", "ResurrectionButton"}) && !g_step)
      preview::ShowChat();
    // Commands, questions and the death menu are input too: the user's own are not interrupted.
    if (g_step && preview::UserInControl() &&
        EditedAny({"WalkDelayCommand", "AllowPartyLeaderLeave", "AllowGuildInClan", "SkipFriendCheck", "SkipGuildCheck", "ResurrectionButton"}))
      return 200;
    if (Edited("ShowGvGDamage")) {
      world.isSiegeMode = 1;
      if (!g_step) {
        const Cell c = At(2, 0);
        preview::Spawn(mode, kPoring, c.x, c.y);
      } else Hit(mode, g_session.m_aid, kMonster, 12486);
      return g_step ? 1100 : 300;
    }
    if (Edited("ResurrectionButton")) return Death(mode);
    if (Edited("QuickSwitchDelay")) {
      if (preview::UserInControl()) return 200;
      // 2 seconds after a switch, then 12: the clock skips the wait.
      const bool late = g_step % 2 != 0;
      const DWORD before = timeGetTime() - (late ? 12000 : 2000);
      g_session.m_swapEquipmentTick = before;
      mode.SendMsg(MM_SWAP_EQUIPMENT, 0, 0, 0, 0);
      const bool switched = g_session.m_swapEquipmentTick != before;
      preview::ChatNotice(late ? (switched ? "12 seconds after a switch: switched again" : "12 seconds after a switch: refused")
                               : (switched ? "2 seconds after a switch: switched again" : "2 seconds after a switch: refused"));
      return 1300;
    }
    if (Edited("WalkDelay")) return UINT_MAX;  // HoldWalk runs every frame
    if (Edited("WalkDelayCommand")) {
      Command(mode, g_step % 2 ? "/walkdelay 1000" : "/walkdelay 50");
      return 2600;
    }
    if (EditedAny({"NoAutoFollow", "AutoFollowDelay"})) return Following(mode);
    if (Edited("AutoFollowStopDelay")) return Losing(mode);
    if (Edited("AllowPartyLeaderLeave")) {
      if (!g_step) {
        g_party = true;
        g_savedLeader = g_session.partyLeader;
        g_session.partyLeader = 1;
        auto& self = g_session.m_partyMembers.emplace_back();
        self.accountId = g_session.m_aid;
        self.name = "Preview";
        self.map = mode.mapName;
        self.leader = self.offline = 0;
        auto& mira = g_session.m_partyMembers.emplace_back();
        mira.accountId = kFirst;
        mira.name = "Mira";
        mira.map = "prontera.rsw";
        mira.leader = mira.offline = 0;
      }
      preview::ChatNotice("/leave as party leader, with Mira online on another map");
      g_asking = true;
      mode.SendMsg(MM_REQ_LEAVE_GROUP, 0, 0, 0, 0);
      g_asking = false;
      return 3500;
    }
    if (Edited("AllowGuildInClan")) {
      world.player->hasSp = 1;  // in a clan
      preview::ChatNotice("/guild Scouts, as a clan member");
      g_guildAsked = true;
      mode.SendMsg(MM_REQ_MAKE_GUILD, reinterpret_cast<int>("Scouts"), 0, 0, 0);
      g_guildAsked = false;
      return 3000;
    }
    if (EditedAny({"SkipFriendCheck", "SkipGuildCheck"})) {
      preview::LookalikeWhisper(Edited("SkipGuildCheck"));
      return 3000;
    }
    if (Edited("ModelCulling")) {
      Wall(mode);
      return UINT_MAX;
    }
    if (Edited("OfficialPal")) {
      // Jobs that share another job's palettes on every service but Korea's.
      ForeignPalettes();
      constexpr short kJobs[] = {JT_CRUSADER, JT_MONK, JT_SAGE, JT_ROGUE};
      for (int i = 0; i < 4; ++i) Player(mode, kFirst + i, -5 + i * 3 + (i > 1), 2, {.job = kJobs[i], .head = 5, .bodyPalette = 2}, "Palette 2");
      return UINT_MAX;
    }
    if (Edited("ShowBGEmblem")) {
      world.isBattleFieldMode = 1;
      if (g_guildMgr) g_guildMgr->SetEmblemVersion(kGuild, 1);
      Player(mode, kFirst, -2, 2, {.job = JT_KNIGHT, .head = 5, .guild = kGuild}, "Guild member");
      Player(mode, kFirst + 1, 2, 2, {.job = JT_PRIEST, .head = 9, .sex = 0, .guild = kGuild}, "Guild member");
      return UINT_MAX;
    }
    if (Edited("NpcSitDead")) {
      // A replay reads the entry's state by itself; the game in play does not.
      const preview::Playing playing;
      Npc(mode, NPC_TYPE, kFirst, -3, 2, JT_PRIEST, "Sitting NPC", PCSTATE_SIT);
      Npc(mode, NPC_TYPE, kFirst + 1, 3, 2, JT_KNIGHT, "Dead NPC", PCSTATE_DEAD);
      return UINT_MAX;
    }
    if (Edited("Intravision")) {
      if (!g_step) {
        Player(mode, kFirst + 1, -3, 2, {.job = JT_ASSASSIN, .head = 7, .effectState = OPTION_CLOAK}, "Cloaked");
        Player(mode, kFirst + 2, 3, 2, {.job = JT_THIEF, .head = 3, .effectState = OPTION_HIDE}, "Hidden");
      }
      return UINT_MAX;
    }
    // The GM and its sword; without a focused setting also a hidden player and a sitting NPC.
    const bool gm = EditedAny({"NoGMSprite", "RestoreGMWeaponTrail"});
    if (!g_step) {
      ListGm(true);
      Player(mode, kFirst, gm ? -3 : -4, 2, {.job = JT_KNIGHT, .head = 5, .weapon = ITEMID_SWORD, .shield = 28901}, "GM");
      const Cell c = At(gm ? -1 : -2, 2);
      preview::Spawn(mode, kPoring, c.x, c.y);
      if (!gm) {
        Player(mode, kFirst + 1, 2, 2, {.job = JT_ASSASSIN, .head = 7, .effectState = OPTION_CLOAK}, "Cloaked");
        const preview::Playing playing;
        Npc(mode, NPC_TYPE, kFirst + 2, 5, 2, JT_PRIEST, "Sitting NPC", PCSTATE_SIT);
      }
      return 400;
    }
    Hit(mode, kFirst, kMonster, 860);
    return 900;
  }

  // ---- AttackTimers ----
  unsigned Attacks(CGameMode& mode) {
    CPlayer& player = *mode.scene->player;
    const bool request = Edited("AttackRequestDelay");
    if (!g_step) {
      preview::ShowChat();
      // The replay's character reaches 20 cells: nothing to chase.
      g_savedRange = g_session.attackRange;
      g_session.attackRange = 1;
      const Cell c = request ? At(1, 0) : Ring(0, 5, 3);
      preview::Spawn(mode, kPoring, c.x, c.y);
    }
    CGameActor* target = Actor(mode, kMonster);
    if (!target) return 500;
    if (request) {
      // Clicks on the target, faster than any delay.
      if (!preview::UserInControl()) player.SendMsg(nullptr, AM_PROCEEDATTACK, kMonster, 2, 0, 0, 0, 0);
      return 30;
    }
    if (g_step % 40 == 0 && !preview::UserInControl()) {
      // A target this slow is chased with the resumed delay. It runs away at its own pace afterwards.
      target->moveSpeed = Edited("ChaseDelay") ? 150 : 400;
      player.SendMsg(nullptr, AM_PROCEEDATTACK, kMonster, 2, 0, 0, 0, 0);
    }
    target->moveSpeed = 110;
    Leg(mode, kMonster, g_step + 1, 5, 3);
    return 330;
  }

  // ---- AllowSkillSpam: F1 held down for a while, as the keyboard repeats it, then let go ----
  unsigned HoldKey() {
    if (!g_step) {
      preview::ShowChat();
      preview::LearnSkill();
      Center(g_windowMgr.EnsureWindow(WID_SHORTCUTWND), 0, -Height() / 4);
    }
    if (preview::UserInControl()) return 200;
    const unsigned beat = g_step % 40;
    if (!beat) preview::ChatNotice("F1 is held down: the skill is cast again and again.");
    if (beat == 32) preview::ChatNotice("F1 is released.");
    if (beat < 32) g_windowMgr.ProcessKeyDown(VK_F1, beat ? 0x403B0001 : 0x003B0001, beat == 0);
    return 100;
  }

  // ---- ClientFixes ----
  unsigned Fixes(CGameMode& mode) {
    if (!Edited("ItemDescBrackets")) {
      static constexpr int kPillars[] = {EF_TETRA_FIRE, EF_TETRA_WATER, EF_TETRA_WIND, EF_TETRA_GROUND};
      static_cast<EffectActor*>(mode.scene->player)->LaunchEffect(kPillars[g_step % 4], vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
      return 1700;
    }
    ITEM_INFO hat;
    hat.itemIndex = 2;
    hat.itemType = TYPE_ARMOR;
    hat.identified = 1;
    hat.quantity = 1;
    hat.SetItemId(2201);
    if (auto* window = static_cast<UIItemCollectionWnd*>(g_windowMgr.EnsureWindow(WID_ITEMCOLLECTIONWND))) {
      window->SendMsg(nullptr, UM_ITEMEXPLANATION, reinterpret_cast<std::intptr_t>(&hat), 0, 0, 0);
      char text[] = "Glasses for scouts. Worn with its set [Scout Boots and Coat] it makes you faster. "
                    "Sold in [Prontera, Payon and Morroc] and given by [Captain Avery] for [Ten Poring Hats].";
      window->m_viewer->Clear();
      window->m_viewer->SendMsg(nullptr, UM_SETTEXT, reinterpret_cast<std::intptr_t>(text), 30, 0, 0);
      Center(window);
    }
    return UINT_MAX;
  }

  unsigned Step(CGameMode& mode, const char* plugin) {
    if (Is(plugin, "CharacterTweaks")) return Tweaks(mode);
    if (Is(plugin, "AttackTimers")) return Attacks(mode);
    if (Is(plugin, "AllowSkillSpam")) return HoldKey();
    if (Is(plugin, "ClientFixes")) return Fixes(mode);
    if (Is(plugin, "NameColors")) return Names(mode);
    if (Is(plugin, "CompanionSkills")) return Companions(mode);
    if (Is(plugin, "Appearance")) Appearance(mode);
    else if (Is(plugin, "CustomShields")) Shields(mode);
    else if (Is(plugin, "CustomJobs")) Jobs(mode);
    else if (Is(plugin, "CustomHomunculi")) Homunculi(mode);
    else return UINT_MAX;
    return 5000;  // the bubbles last about as long
  }
}

namespace preview {
  bool InstallCharacterDemo(const RoHostApi* host) {
    return ro::HookVirtual<&CGameMode::SendMsg>(host, &Server::SendMsgDetour, g_sendMsg, kOwner) &&
           ro::Hook(host, &CConnection::Send, &Requests::SendDetour, g_send, kOwner) &&
           ro::Hook(host, &UIWindowMgr::Confirm, &Questions::ConfirmDetour, g_confirm, kOwner) &&
           ro::Hook(host, &PakRegistry::Read, &Files::ReadDetour, g_read, kOwner) &&
           ro::Hook(host, &PakRegistry::Exists, &Files::ExistsDetour, g_exists, kOwner) &&
           ro::HookVirtual<&CEmblemRes::Load>(host, &Emblem::LoadDetour, g_loadEmblem, kOwner) &&
           ro::HookSystem(host, "user32.dll", "GetAsyncKeyState", &KeyState, g_keyState, kOwner);
  }

  void HoldShift(bool held) { g_shift = held; }
  void HoldPlace(bool held) { g_inPlace = held; }

  void StartCharacterDemo(const char* plugin) {
    Undo();
    char category[32] = "";
    GetEnvironmentVariableA("RO_PREVIEW_CATEGORY", category, sizeof(category));
    g_serving = Is(category, "Character") || Is(category, "Camera");
    g_samples = Is(plugin, "Appearance");
    g_inPlace = false;
    if (GetEnvironmentVariableA("RO_PREVIEW_SETTING", g_setting, sizeof(g_setting)) >= sizeof(g_setting)) g_setting[0] = 0;
    g_lastElapsed = g_next = g_step = 0;
    g_lastMove = g_lastAttack = g_lastLine = 0;
  }

  void CharacterDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs) {
    if (!mode || !mode->scene || !mode->scene->player) return;
    if (elapsedMs < g_lastElapsed) StartCharacterDemo(plugin);  // the scene restarted
    g_lastElapsed = elapsedMs;
    if (elapsedMs < 200) return;
    if (Is(plugin, "CharacterTweaks") && WalkScene()) HoldWalk(*mode, elapsedMs);
    if (elapsedMs < g_next) return;
    if (!g_step) g_windowMgr.CloseWindow(WID_MINIMAPZOOMWND);
    const unsigned delay = Step(*mode, plugin);
    g_next = delay == UINT_MAX ? UINT_MAX : elapsedMs + delay;
    ++g_step;
  }
}
