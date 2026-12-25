// Character category: real actors entered through the game's own stand-entry, skill and effect paths, so each
// provider's hooks run exactly as in play. No packets are sent: the replay connection drops every send.
#include "CharacterDemo.h"
#include "CameraDemo.h"
#include "LocalPlay.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Replay/Replay.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Effects/Core/EffectTypes.h"
#include "Contents/Items/ItemId.h"
#include "Contents/Jobs/JobId.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/World/World.h"
#include "Network/Packets/NoticeEnums.h"
#include "Script/LuaScript.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <list>
#include <string>
#include <vector>
#include <windows.h>

namespace {
  constexpr unsigned kFirst = 0x7f000041;  // up to 9 preview actors
  int g_previous = -1;
  unsigned g_lastElapsed;

  bool Is(const char* plugin, const char* name) { return std::strcmp(plugin, name) == 0; }

  struct Look {
    short job, head, headPalette, bodyPalette;
    int weapon, shield;
    unsigned char sex;
    int effectState;
    short font;
  };

  void Remove(CGameMode& mode, unsigned aid) {
    if (CGameActor* actor = mode.scene->GetGameActorByAID(aid)) actor->SendMsg(nullptr, AM_OUTOFSIGHT, 0, 0, 0, 0, 0, 0);
  }

  // A repeated stand entry keeps the old sprites, so a look change re-enters the actor.
  void Player(CGameMode& mode, unsigned aid, int dx, int dy, const Look& look, const char* name) {
    Remove(mode, aid);
    const auto& header = Replay::Instance().header;
    const int x = header.cellX + dx, y = header.cellY + dy;
    const unsigned char pos[] = {static_cast<unsigned char>(x >> 2), static_cast<unsigned char>(((x & 3) << 6) | (y >> 4)),
                                 static_cast<unsigned char>(((y & 15) << 4) | 4)};
    const long long weapon = static_cast<unsigned>(look.weapon) | (static_cast<long long>(look.shield) << 32);
    mode.SpawnStateActor(PC_TYPE, aid, aid, 150, 0, 0, look.effectState, look.job, look.head, weapon, 0, 0, 0,
                         look.headPalette, look.bodyPalette, 0, 0, 0, 0, 0, 0, 0, look.sex, pos, 5, 5, PCSTATE_STAND,
                         99, look.font, 100, 100, 0, name, 0);
  }

  void Npc(CGameMode& mode, unsigned char type, unsigned aid, int dx, int dy, short job, const char* name) {
    Remove(mode, aid);
    const auto& header = Replay::Instance().header;
    const int x = header.cellX + dx, y = header.cellY + dy;
    const unsigned char pos[] = {static_cast<unsigned char>(x >> 2), static_cast<unsigned char>(((x & 3) << 6) | (y >> 4)),
                                 static_cast<unsigned char>(((y & 15) << 4) | 4)};
    mode.SpawnStateActor(type, aid, 0, 150, 0, 0, 0, job, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, pos, 1, 1,
                         PCSTATE_STAND, 1, 0, 100, 100, 0, name, 0);
  }

  void Say(CGameMode& mode, unsigned aid, const char* text) {
    if (CGameActor* actor = mode.scene->GetGameActorByAID(aid))
      actor->SendMsg(nullptr, AM_CHAT, reinterpret_cast<std::intptr_t>(text), 0, 0, 0, 0, 0);
  }

  // Appearance: the same job across palettes and hair styles past the 46-entry table, named by the plugin's hooks.
  void Appearance(CGameMode& mode, int phase) {
    for (int i = 0; i < 4; ++i) {
      const int index = phase * 4 + i;
      Look look{JT_KNIGHT, static_cast<short>(index % 2 ? 46 + index % 8 : 1 + index % 30), static_cast<short>(index % 8),
                static_cast<short>(index % 4), 0, 0, static_cast<unsigned char>(i % 2), 0, 0};
      char name[32];
      std::snprintf(name, sizeof(name), "Hair %d / pal %d", look.head, look.bodyPalette);
      Player(mode, kFirst + i, -3 + i * 2, 2, look, name);
    }
  }

  // CustomShields: the four built-in shield sprites plus every Lua-defined type up to Max_Shield.
  void Shields(CGameMode& mode, int phase) {
    std::vector<int> shields = {ITEMID_GUARD, ITEMID_BUCKLER, ITEMID_SHIELD, ITEMID_MIRROR_SHIELD};
    if (LuaScript* script = g_session.m_hotkeyScript) {
      const int max = script->GlobalInteger("Max_Shield");
      for (int type = 5; type < max && shields.size() < 12; ++type) shields.push_back(type);
    }
    for (int i = 0; i < 3; ++i) {
      const int shield = shields[(phase * 3 + i) % shields.size()];
      char name[32];
      std::snprintf(name, sizeof(name), "Shield %d", shield);
      Player(mode, kFirst + i, -2 + i * 2, 2, {JT_CRUSADER, 5, 0, 0, ITEMID_SWORD, shield, static_cast<unsigned char>(i % 2), 0, 0}, name);
    }
  }

  // CustomJobs: official jobs plus every PCPaths id the server's Lua defines.
  void Jobs(CGameMode& mode, int phase) {
    std::vector<int> jobs = {JT_NOVICE, JT_SWORDMAN, JT_KNIGHT, JT_PRIEST, JT_WIZARD, JT_HUNTER, JT_ASSASSIN, JT_RUNE_KNIGHT};
    if (LuaScript* script = g_session.m_hotkeyScript) {
      std::list<int> keys = script->TableKeys("PCPaths");
      for (int id : keys) if (id > JT_2004_JOB_LAST && id < JT_MER_LIF && jobs.size() < 24) jobs.push_back(id);
    }
    for (int i = 0; i < 3; ++i) {
      const int job = jobs[(phase * 3 + i) % jobs.size()];
      const char* name = g_session.GetJobName(static_cast<unsigned>(job), i % 2);
      Player(mode, kFirst + i, -2 + i * 2, 2, {static_cast<short>(job), 4, 0, 0, 0, 0, static_cast<unsigned char>(i % 2), 0, 0},
             name && *name ? name : "Job");
    }
  }

  // CharacterTweaks: a GM-listed account (GM sprite unless NoGMSprite) beside a cloaked one (Intravision).
  void Tweaks(CGameMode& mode, int phase) {
    if (phase) return;
    const unsigned gm = kFirst;
    if (std::find(g_monsterJobs.begin(), g_monsterJobs.end(), static_cast<int>(gm)) == g_monsterJobs.end())
      g_monsterJobs.push_back(static_cast<int>(gm));
    Player(mode, gm, -2, 2, {JT_KNIGHT, 5, 0, 0, ITEMID_SWORD, 0, 1, 0, 0}, "GM");
    Player(mode, kFirst + 1, 2, 2, {JT_ASSASSIN, 7, 0, 0, 0, 0, 0, OPTION_CLOAK, 0}, "Cloaked");
  }

  // NameColors: one character per @font value, each speaking so its bubble is coloured.
  void Names(CGameMode& mode, int phase) {
    if (!phase) {
      for (int i = 0; i < 9; ++i) {
        char name[16];
        std::snprintf(name, sizeof(name), "Font %d", i + 1);
        Player(mode, kFirst + i, -4 + i, 2 + (i % 2) * 2, {JT_NOVICE, static_cast<short>(1 + i), 0, 0, 0, 0,
                                                          static_cast<unsigned char>(i % 2), 0, static_cast<short>(i + 1)}, name);
      }
    }
    char text[48];
    for (int i = 0; i < 9; ++i) {
      std::snprintf(text, sizeof(text), "Font %d : hello (%d)", i + 1, phase);
      Say(mode, kFirst + i, text);
    }
  }

  // CustomHomunculi / CompanionSkills: homunculi entered as companions; the latter casts their skills.
  void Homunculi(CGameMode& mode, int phase, bool cast) {
    static const short kJobs[] = {JT_MER_LIF, JT_MER_AMISTR, JT_MER_FILIR, JT_MER_VANILMIRTH};
    if (!cast || !phase) {
      for (int i = 0; i < 2; ++i) {
        const short job = kJobs[(phase * 2 + i) % std::size(kJobs)];
        const char* name = g_session.GetJobName(static_cast<unsigned>(job), -1);
        Npc(mode, NPC_HO_TYPE, kFirst + i, -2 + i * 4, 2, job, name && *name ? name : "Homunculus");
      }
    }
    if (cast) {
      static const unsigned short kSkills[] = {HLIF_HEAL, HAMI_CASTLE, HFLI_MOON, HVAN_CAPRICE};
      mode.ReceiveSkillUse(kSkills[phase % std::size(kSkills)], 1, kFirst + phase % 2, g_session.m_aid, true);
    }
  }
}

namespace preview {
  void CharacterDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs) {
    if (!mode || !mode->scene || !mode->scene->player) return;
    if (elapsedMs < g_lastElapsed) g_previous = -1;  // scene restarted
    g_lastElapsed = elapsedMs;
    if (elapsedMs < 400) return;
    const int phase = static_cast<int>((elapsedMs - 400) / 3000);
    if (phase == g_previous) return;
    g_previous = phase;
    CGameMode& game = *mode;
    if (Is(plugin, "Appearance")) Appearance(game, phase);
    else if (Is(plugin, "CustomShields")) Shields(game, phase);
    else if (Is(plugin, "CustomJobs")) Jobs(game, phase);
    else if (Is(plugin, "CharacterTweaks")) Tweaks(game, phase);
    else if (Is(plugin, "NameColors")) Names(game, phase);
    else if (Is(plugin, "CustomHomunculi")) Homunculi(game, phase, false);
    else if (Is(plugin, "CompanionSkills")) Homunculi(game, phase, true);
    else if (Is(plugin, "AttackTimers")) {
      // Repeated attack on the sparring target: UpdatePendingAction's chase and request timers run as in play.
      if (!phase) game.scene->player->SendMsg(nullptr, AM_PROCEEDATTACK, 0x7f000001, 1, 0, 0, 0, 0);
    } else if (Is(plugin, "AllowSkillSpam")) {
      // The held hotkey repeats Bash on the combat scene's target, which Combat.cpp spawns. Once the user takes
      // over, F1 is theirs to press or hold.
      if (!phase) LearnSkill();
      if (!UserInControl()) for (int i = 0; i < 3; ++i) game.ReceiveSkillUse(SM_BASH, 10, g_session.m_aid, 0x7f000001, true);
    } else if (Is(plugin, "ClientFixes")) {
      // Tetra Vortex pillars: the textures TetraVortexBlack drops.
      static const int kPillars[] = {EF_TETRA_FIRE, EF_TETRA_WATER, EF_TETRA_WIND, EF_TETRA_GROUND};
      static_cast<EffectActor*>(game.scene->player)->LaunchEffect(kPillars[phase % std::size(kPillars)], vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
    }
  }
}
