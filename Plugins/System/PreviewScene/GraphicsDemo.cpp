// In-scene events for Graphics previews. Every event goes through the client's own receivers or actor messages, so
// the provider under preview sees exactly what a server packet would produce. RO_PREVIEW_SETTING selects the event
// that displays the edited setting; without one each plugin cycles through its representative events.
#include "GraphicsDemo.h"
#include "CameraDemo.h"
#include "Combat.h"
#include "PerformanceDemo.h"
#include "ProviderApi.h"
#include "RoPlugin.h"

#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/GameModeEnums.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Camera/Camera.h"
#include "Contents/CombatTypes.h"
#include "Contents/Configuration/ServiceOptions.h"
#include "Contents/Effects/Core/Effect.h"
#include "Contents/Effects/Core/EffectLists.h"
#include "Contents/Effects/Core/EffectTypes.h"
#include "Contents/Effects/Core/MsgEffect.h"
#include "Contents/Effects/Core/RagEffect.h"
#include "Contents/Jobs/JobId.h"
#include "Contents/Jobs/JobInheritance.h"
#include "Contents/Items/ItemId.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/World/World.h"
#include "Contents/World/WorldModelView.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/NoticeEnums.h"
#include "Network/Packets/PacketId.h"
#include "Resource/World/TerrainResource.h"
#include "UI/GameSettings/TalkType.h"
#include "UI/Window/UIWindowMgr.h"

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <windows.h>

namespace {
  char g_setting[40];
  constexpr std::uint32_t kAuraGid = 0x7f000020;
  constexpr std::uint32_t kSongUnit = 0x7f000030;
  constexpr int kFirstCostumeAura = 1325, kCostumeAuraCount = 22;

  bool Is(const char* plugin, const char* name) { return std::strcmp(plugin, name) == 0; }
  bool Edited(const char* key) { return std::strcmp(g_setting, key) == 0; }
  bool EditedAny(std::initializer_list<const char*> keys) {
    for (const char* key : keys) if (Edited(key)) return true;
    return false;
  }

  // Options a scene changes, put back before the next scene: it runs in the same process.
  struct ChangedOption {
    int option;
    bool value;
  } g_changed[4];
  unsigned g_changedCount;

  void SetOption(int option, bool value) {
    const bool current = ServiceOptions::Get(option);
    if (current == value || g_changedCount == std::size(g_changed)) return;
    g_changed[g_changedCount++] = {option, current};
    ServiceOptions::Set(option, value);
  }

  void RestoreOptions() {
    while (g_changedCount) {
      const ChangedOption& changed = g_changed[--g_changedCount];
      ServiceOptions::Set(changed.option, changed.value);
    }
  }

  // The jokes of Frost Joke and Scream are public chat lines the client sends itself: the server's answer puts them
  // over the caster's head.
  bool g_joking;
  bool (CConnection::*g_send)(int, const void*);
  struct Server : CConnection {
    bool Answer(int bytes, const void* data) {
      unsigned char packet[0x200];
      std::uint16_t type = 0;
      const bool echo = g_joking && bytes > 4 && bytes <= static_cast<int>(sizeof(packet));
      if (echo) {  // read first: Send may scramble the packet's type in place
        std::memcpy(packet, data, bytes);
        std::memcpy(&type, packet, sizeof(type));
      }
      const bool sent = (this->*g_send)(bytes, data);
      CGameMode* game = type == ID_CZ_MOVE_ITEM_FROM_BODY_TO_STORE ? g_modeMgr.GetGameMode() : nullptr;  // public chat
      if (game) {
        const std::uint16_t header[] = {ID_ZC_NOTIFY_PLAYERCHAT, static_cast<std::uint16_t>(bytes)};
        std::memcpy(packet, header, sizeof(header));
        game->ReceiveBroadcast(packet);
      }
      return sent;
    }
  };

  // Frames what the scenario shows, unless the user already moved the camera. The manager sends a new scene's own view
  // around the time the demo starts: the frame is applied again for a moment (GraphicsDemo).
  struct {
    unsigned rotation, distance, tilt;
    bool hud, set;
  } g_frame;
  constexpr unsigned kFrameMs = 2000;
  void Frame(unsigned rotation, unsigned distance, unsigned tilt, bool hud = false) {
    if (preview::UserHasView()) return;
    g_frame = {rotation, distance, tilt, hud, true};
    using SetView = bool (*)(unsigned, unsigned, unsigned, bool);
    const HMODULE scene = GetModuleHandleA("BenchmarkScene.dll");
    const auto view = scene ? reinterpret_cast<SetView>(GetProcAddress(scene, "BenchmarkScene_ViewV1")) : nullptr;
    if (view) view(rotation, distance, tilt, hud);
  }

  CGameActor* Target(CWorld& world) {
    for (CGameActor* actor : world.actors)
      if (actor && actor->objectType == NPC_MOB_TYPE) return actor;
    return nullptr;
  }

  void Hit(CGameMode& game, std::uint32_t source, std::uint32_t target, int damage, std::int16_t count, unsigned char type) {
    game.ReceiveActorAction(source, target, g_session.GetServerTime(), 480, 288, damage, count, type, 0, 0);
  }

  // ZC_NOTIFY_SKILL: the multi-hit skill message whose extra hits SkillAttackAnimation answers.
  void SkillHit(CGameMode& game, std::uint16_t skill, std::uint32_t target, int damage, std::int16_t hits) {
#pragma pack(push, 1)
    struct {
      std::uint16_t packetType = 0x114, skillId;
      std::uint32_t aid, targetId, startTime, attackMt = 480, attackedMt = 288;
      int damage;
      std::int16_t level = 10, count;
      unsigned char action = DMG_MULTI_HIT;
    } packet;
#pragma pack(pop)
    static_assert(sizeof(packet) == 0x21);
    packet.skillId = skill;
    packet.aid = g_session.m_aid;
    packet.targetId = target;
    packet.startTime = g_session.GetServerTime();
    packet.damage = damage;
    packet.count = hits;
    game.ReceiveNotifySkill(reinterpret_cast<const unsigned char*>(&packet));
  }

  void Recovery(CGameActor& actor, int amount, bool sp) {
    actor.SendMsg(nullptr, AM_MAKE_NUMBER, amount, sp ? 0xFF0000FFu : 0xFF00FF00u, MET_NUMBER_HEAL, 0, 0, 0);
    actor.LaunchEffect(sp ? EF_SPTIME : EF_HPTIME, vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
  }

  void Status(CGameMode& game, int type, bool on) {
    game.ApplyStatusChange(g_session.m_aid, on ? 1 : 0, type, 600000, 0, 0, 0, 0, 600000);
  }

  // ZC_SPRITE_CHANGE2 LOOK_WEAPON: a weapon, by its item, in the novice's hand for the weapon layer passes.
  void Weapon(CGameMode& game, int item) {
    unsigned char packet[15]{};
    const std::uint16_t id = 0x1d7;
    std::memcpy(packet, &id, 2);
    std::memcpy(packet + 2, &g_session.m_aid, 4);
    packet[6] = LOOK_WEAPON;
    std::memcpy(packet + 7, &item, 4);
    game.ReceiveSpriteChange2(packet);
  }

  // ZC_NOTIFY_MOVE from where the actor stands.
  void Walk(CGameMode& game, CGameActor& actor, int x, int y) {
    int column, row, subColumn, subRow;
    game.WorldSubcell(actor.placement.position.x, actor.placement.position.z, column, row, subColumn, subRow);
    const int route[] = {static_cast<int>(g_session.GetServerTime()), column, row, subColumn, subRow, x, y};
    actor.SendMsg(nullptr, AM_MOVE, reinterpret_cast<std::intptr_t>(route), 0, 0, 0, 0, 0);
  }

  // The player stands on the cell at once, as CGameMode::ReceiveActorHighJump (not in the plugin exe) does it. A walk
  // would still be under way when a setting is compared.
  void Place(CGameMode& game, int x, int y) {
    CPlayer& player = *game.scene->player;
    vector3d position{0.0f, 0.0f, 0.0f};
    game.CellCenter(x, y, position.x, position.z);
    position.y = game.scene->terrain->Height(position.x, position.z);
    player.damageDest = {position.x, position.z};
    player.placement.position = position;
  }

  // The village's people and monsters (scripts/preview_room.py): each walks between two cells of the square, or stands
  // on one. Hair and clothes palettes give the square strong, different colours.
  struct Resident {
    short job, head, palette;
    int weapon;
    unsigned char sex;
    short x, y, toX, toY;
  };
  constexpr std::uint32_t kResidents = 0x7f000060;
  constexpr Resident kVillage[] = {
    {JT_KNIGHT, 5, 3, ITEMID_SWORD, 1, 24, 16, 24, 16},
    {JT_PRIEST, 9, 1, 0, 0, 16, 23, 16, 23},
    {JT_WIZARD, 12, 6, 0, 0, 27, 13, 24, 12},
    {JT_HUNTER, 3, 2, 0, 1, 13, 26, 13, 22},
    {1113, 0, 0, 0, 0, 25, 17, 25, 17},  // Drops, the knight's target
    {1002, 0, 0, 0, 0, 22, 14, 18, 15},  // Poring
    {1031, 0, 0, 0, 0, 14, 20, 17, 18},  // Poporing
    {1242, 0, 0, 0, 0, 21, 24, 24, 21},  // Marin
    {1063, 0, 0, 0, 0, 29, 10, 26, 10},  // Lunatic
    {1049, 0, 0, 0, 0, 11, 28, 11, 25},  // Picky
    {1014, 0, 0, 0, 0, 18, 27, 18, 27},  // Spore
  };

  void Village(CGameMode& game, unsigned step) {
    for (std::size_t i = 0; i < std::size(kVillage); ++i) {
      const Resident& r = kVillage[i];
      const auto aid = kResidents + static_cast<std::uint32_t>(i);
      if (!step) {
        const bool monster = g_session.IsMonsterClass(r.job);
        // Replay position: 10 bits each for x and y, then four for the facing direction.
        const unsigned char posDir[] = {static_cast<unsigned char>(r.x >> 2), static_cast<unsigned char>(((r.x & 3) << 6) | (r.y >> 4)),
                                        static_cast<unsigned char>(((r.y & 15) << 4) | 4)};
        game.SpawnStateActor(monster ? NPC_MOB_TYPE : PC_TYPE, aid, monster ? 0 : aid, 260, 0, 0, 0, r.job, r.head, r.weapon, 0, 0, 0,
                             r.palette, r.palette, 0, 0, 0, 0, 0, 0, 0, r.sex, posDir, 1, 1, PCSTATE_STAND, 1, 0, -1, -1, 0, "", 0);
      } else if (r.x != r.toX || r.y != r.toY) {
        if (CGameActor* actor = game.scene->GetGameActorByAID(aid)) Walk(game, *actor, step % 2 ? r.toX : r.x, step % 2 ? r.toY : r.y);
      }
    }
    if (step) Hit(game, kResidents, kResidents + 4, 120, 1, DMG_NORMAL);
  }

  // A normal monster, a mini-boss and a boss around the player, each with part of its HP left. Bars are up to 255
  // pixels wide at any zoom: two monsters on the left at different depths and the boss on the right leave room for it.
  constexpr std::uint32_t kLineup = 0x7f000080;
  void Lineup(CGameMode& game) {
    struct Monster {
      short job, x, y;
      int hp;
      unsigned char boss;
    };
    static constexpr Monster kMonsters[] = {
      {1002, 16, 23, 70, 0},  // Poring
      {1096, 21, 25, 55, 1},  // Angeling
      {1039, 24, 17, 40, 2},  // Baphomet
    };
    for (std::size_t i = 0; i < std::size(kMonsters); ++i) {
      const Monster& m = kMonsters[i];
      const unsigned char posDir[] = {static_cast<unsigned char>(m.x >> 2), static_cast<unsigned char>(((m.x & 3) << 6) | (m.y >> 4)),
                                      static_cast<unsigned char>(((m.y & 15) << 4) | 4)};
      game.SpawnStateActor(NPC_MOB_TYPE, kLineup + static_cast<std::uint32_t>(i), 0, 200, 0, 0, 0, m.job, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                           0, 0, 0, 0, posDir, 1, 1, PCSTATE_STAND, 1, 0, 100, m.hp, m.boss, "", 0);
    }
  }

  // Porings around the player, all in a close view.
  constexpr std::uint32_t kRing = 0x7f0000a0;
  void Ring(CGameMode& game) {
    static constexpr short kCells[][2] = {{18, 21}, {21, 23}, {19, 24}, {23, 22}, {17, 23}};
    for (std::size_t i = 0; i < std::size(kCells); ++i) {
      const short x = kCells[i][0], y = kCells[i][1];
      const unsigned char posDir[] = {static_cast<unsigned char>(x >> 2), static_cast<unsigned char>(((x & 3) << 6) | (y >> 4)),
                                      static_cast<unsigned char>(((y & 15) << 4) | 4)};
      game.SpawnStateActor(NPC_MOB_TYPE, kRing + static_cast<std::uint32_t>(i), 0, 200, 0, 0, 0, 1002, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                           0, 0, 0, posDir, 1, 1, PCSTATE_STAND, 1, 0, -1, -1, 0, "", 0);
    }
  }
  // A crowd for the renderers: their settings speed up busy scenes, and an empty room leaves them nothing to do.
  constexpr std::uint32_t kCrowd = 0x7f000100;
  void Crowd(CGameMode& game) {
    static constexpr short kJobs[] = {1002, 1031, 1113, 1063, 1049};  // Poring, Poporing, Drops, Lunatic, Picky
    constexpr int kSide = 16;
    for (int i = 0; i < kSide * kSide; ++i) {
      const int x = 5 + 2 * (i % kSide), y = 5 + 2 * (i / kSide);
      const unsigned char posDir[] = {static_cast<unsigned char>(x >> 2), static_cast<unsigned char>(((x & 3) << 6) | (y >> 4)),
                                      static_cast<unsigned char>(((y & 15) << 4) | (i % 8))};
      game.SpawnStateActor(NPC_MOB_TYPE, kCrowd + static_cast<std::uint32_t>(i), 0, 200, 0, 0, 0, kJobs[i % std::size(kJobs)], 0, 0, 0, 0,
                           0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, posDir, 1, 1, PCSTATE_STAND, 1, 0, -1, -1, 0, "", 0);
    }
  }

  void SongUnit(CGameMode& game, int x, int y, unsigned index) {
#pragma pack(push, 1)
    struct {
      std::int16_t id = 0x11f, length = 0x13;
      std::uint32_t aid = kSongUnit, owner;
      std::int16_t x, y;
      unsigned char type = 170;  // the Apple of Idun
      signed char level = 5;
      unsigned char visible = 1;
    } packet;
#pragma pack(pop)
    packet.aid += index;
    packet.owner = g_session.m_aid;
    packet.x = static_cast<std::int16_t>(x);
    packet.y = static_cast<std::int16_t>(y);
    game.ReceiveGroundSkill8(reinterpret_cast<const unsigned char*>(&packet));
  }

  void Hat(std::uint32_t aid, int effect, bool on) {
    if (!on) {
      g_effectMgr->Retire(static_cast<int>(aid), effect);
      return;
    }
    if (CEffect* spawned = g_effectMgr->Spawn(static_cast<int>(aid), effect, 0.0f, 0.0f, 0.0f, 0, -1, 0, 0))
      spawned->headAttached = 1;
  }

  using AuraLimit = bool (*)(int*, int*);

  // A session control of a previewed plugin's panel, through the same export the manager's settings use.
  void PanelControl(CGameMode& game, const char* dll, const char* key, int value) {
    const HMODULE module = GetModuleHandleA(dll);
    const auto set = module ? reinterpret_cast<preview::Setting>(GetProcAddress(module, preview::kSettingExport)) : nullptr;
    if (set) set(&game, key, value, false);
  }

  // Returns the delay until the next event, or 0 to stop.
  unsigned Event(CGameMode& game, const char* plugin, unsigned step) {
    CWorld& world = *game.scene;
    CPlayer& player = *world.player;
    const std::uint32_t self = g_session.m_aid;
    CGameActor* target = Target(world);

    if (Is(plugin, "DamageDigits")) {
      if (!target) return 500;
      enum { HitE, CriticalE, TotalE, RedE, BlueE, HealE, SpE, Count };
      int kind = static_cast<int>(step % Count);
      if (EditedAny({"Hit", "HitStyle", "HitGradient"})) kind = HitE;
      else if (EditedAny({"Critical", "CriticalStyle", "CriticalGradient"})) kind = CriticalE;
      else if (EditedAny({"Total", "TotalStyle", "TotalGradient"})) kind = TotalE;
      else if (EditedAny({"Red", "RedStyle", "RedGradient"})) kind = RedE;
      else if (EditedAny({"Blue", "BlueStyle", "BlueGradient"})) kind = BlueE;
      else if (EditedAny({"Heal", "HealStyle", "HealGradient"})) kind = HealE;
      else if (EditedAny({"Sp", "SpGradient"})) kind = SpE;
      else if (Edited("Burst")) kind = CriticalE;  // only critical hits have one
      // The digits' shape: a multi-hit total stands still at full size, where other numbers shrink as they fly.
      const bool shape = EditedAny({"Size", "Spacing", "Weight", "Slant", "Outline", "Gloss", "Ink", "Depth", "Impact", "Gleam", "Highlight"});
      if (shape) kind = TotalE;
      Frame(45, 200, 28);
      if (!step) preview::Spawn(game, 1002, 19, 21);  // a little to the left: a new number is wide, and drifts to the right
      if (*g_setting) {
        // The edited kind of number, often enough that a fresh one is always in view.
        if (Edited("Style")) kind = step % 3 == 2 ? HealE : step % 3 ? CriticalE : HitE;  // only "By hit type" styles healing
        constexpr std::uint32_t kWhite = 0xFFFFFFFFu;
        const auto number = [](CGameActor& actor, int value, std::uint32_t color, int type) {
          actor.SendMsg(nullptr, AM_MAKE_NUMBER, value, color, type, 0, 0, 0);
        };
        switch (kind) {
        case HitE: number(*target, 12486, kWhite, MET_NUMBER); break;
        case CriticalE: number(*target, 135790, kWhite, MET_NUMBER_CRITICAL); break;
        case TotalE:
          // The pale glint shows on dark digits: the blue ones.
          number(shape ? player : *target, 24690, Edited("Gleam") ? 0xFF1E90FFu : 0xFFFFFF00u, MET_NUMBER_TOTAL);
          // The bounce and the glint live only in a number's first quarter second.
          return EditedAny({"Impact", "Gleam"}) ? 400 : 1200;
        case RedE: number(player, 468, 0xFFFF0000u, MET_NUMBER); break;
        case BlueE: number(*target, 8642, 0xFF1E90FFu, MET_NUMBER); break;
        case HealE: Recovery(player, 2468, false); return 1200;
        case SpE: Recovery(player, 135, true); return 1200;
        }
        return 600;
      }
      switch (kind) {
      case HitE: preview::Attack(game, 12486, false); break;
      case CriticalE: preview::Attack(game, 135790, true); break;
      case TotalE: Hit(game, self, target->render.accountId, 24690, 3, DMG_MULTI_HIT); break;
      case RedE: Hit(game, target->render.accountId, self, 468, 1, DMG_NORMAL); break;
      case BlueE: target->SendMsg(nullptr, AM_MAKE_NUMBER, 8642, 0xFF1E90FFu, MET_NUMBER, 0, 0, 0); break;
      // Recovery as the game shows it after a heal: HP, then the SP regeneration tick shortly after, so the stacking
      // of two close recovery numbers is visible. The SP step follows the heal step 150 ms later.
      case HealE: Recovery(player, 2468, false); return 150;
      case SpE: Recovery(player, 135, true); return 1650;
      }
      return 1800;
    }
    if (Is(plugin, "DamageNumbers")) {
      if (!target) return 500;
      Frame(45, 150, 26);
      SetOption(TT_EXTEND_DAMAGE_ON_OFF, false);  // the game's own display of large numbers
      preview::Attack(game, 1357902, step % 2 != 0);
      return 900;
    }
    if (Is(plugin, "FixMissInitialScale")) {
      if (!target) return 500;
      Frame(45, 150, 24);
      if (step == 0) SetOption(TT_MISS_EFFECT_ON_OFF, true);
      // A zero-damage normal attack is the server's miss: the client shows Miss over the target.
      Hit(game, self, target->render.accountId, 0, 1, DMG_NORMAL);
      return 1400;
    }
    if (Is(plugin, "SkillAttackAnimation")) {
      if (!target) return 500;
      Frame(45, 130, 22);
      g_msgEffectShowSpecial = false;  // the numbers of nine hits would cover the caster, whose moves this is about
      const bool vulcan = Edited("ArrowVulcan") || (!Edited("SonicBlow") && step % 2);
      SkillHit(game, vulcan ? CG_ARROWVULCAN : AS_SONICBLOW, target->render.accountId, vulcan ? 9000 : 16000, vulcan ? 9 : 8);
      return 3200;
    }
    if (Is(plugin, "HealthBars")) {
      Frame(45, 190, 24);
      SetOption(TT_MONSTERHP_ON_OFF, true);
      if (!game.playerGaugeWindow) game.SendMsg(MM_TOGGLE_PLAYERGAGE, 0, 0, 0, 0);
      Lineup(game);
      return 0;
    }
    if (std::strncmp(plugin, "Renderer", 8) == 0) {
      Crowd(game);
      return 0;
    }
    if (Is(plugin, "Upscaler")) {
      if (Edited("World")) {
        // Right up to the fruit stall: its small painted textures are enlarged several times.
        if (!step && !preview::UserInControl()) Place(game, 27, 22);
        Frame(45, 100, 14);
        return 0;
      }
      Frame(45, 100, 14);  // both enlarge: the characters, and the house behind them
      Village(game, step);
      return 2600;
    }
    if (Is(plugin, "Antialiasing")) {
      // Up to the fruit stall, turned so that its boards run at shallow angles, where the stair steps are longest.
      if (!step && !preview::UserInControl()) Place(game, 26, 23);
      Frame(20, 100, 14);
      return 0;
    }
    if (Is(plugin, "StableModelDepth")) {
      // Beside a joint, where two pieces of the wall overlap in a narrow strip. The flicker of their shared faces needs
      // a moving view: rocked by ten degrees each way.
      // The spacing only counts while the models are separated. Repeated: restoring the settings resets it.
      if (Edited("Spacing")) PanelControl(game, "StableModelDepth.dll", "SeparateModels", 1);
      if (preview::UserInControl()) return 100;
      if (!step) Place(game, 24, 25);
      const unsigned phase = step % 40;
      Frame((350 + (phase < 20 ? phase : 40 - phase)) % 360, 100, 16);
      return 100;
    }
    if (Is(plugin, "SpriteDepth")) {
      // Back and forth behind the two flower baskets, which hide the feet of the upright character and nothing else.
      Frame(0, 120, 22);
      if (preview::UserInControl()) return 2200;
      if (!step) Place(game, 22, 29);
      else Walk(game, player, step % 2 ? 24 : 22, 29);
      return 2200;
    }
    if (Is(plugin, "SmoothSprites")) {
      // The plugin fills in the looping motions: Porings that bounce on the spot around her, close up. She stands still,
      // as a walk would move the view.
      Frame(45, 100, 35);
      Ring(game);
      return 0;
    }
    if (Is(plugin, "MagicPowerGlow")) {
      Frame(45, 110, 40);  // steep: this scene looks above the player's head, and a low view cuts off the feet
      if (!step) {
        Weapon(game, ITEMID_ROD);  // the glow redraws the weapon layer: it reads best on dark wood
        player.SendMsg(nullptr, AM_STATUS_CHANGE, EFST_MAGICPOWER, 1, 0, 0, 0, 0);
        const vector3d& at = player.placement.position;
        player.Face(at.x + 10.0f, at.z - 10.0f);
      }
      // The game draws a weapon only in the ready and attack poses, not in the idle one a walk ends in.
      if (player.render.animation == SPRITE_ACTION_STAND) player.SetAction(SPRITE_ACTION_ATTACKWAIT, 4, MT_LOOP);
      return 500;
    }
    if (Is(plugin, "WeaponTrails")) {
      if (!step) Weapon(game, ITEMID_SWORD);
      // ElementalTint reads the player's own status list, which only the status receiver fills.
      if (!step && Edited("ElementalTint")) {
        Status(game, EFST_PROPERTYFIRE, true);
        if (player.skillEffect) player.skillEffect->count = 0;  // no icon of the status at the edge of the screen
      }
      Frame(45, 105, 42);
      if (!target) {  // the dark hall, where the light shows best, has no monster of its own
        preview::Spawn(game, 1002, 22, 20);
        return 100;
      }
      SetOption(TT_MISS_EFFECT_ON_OFF, false);
      // One slow swing after another, all missing: no number and no hit effect over the trail.
      game.ReceiveActorAction(self, target->render.accountId, g_session.GetServerTime(), 1800, 288, 0, 1, DMG_NORMAL, 0, 0);
      return 750;
    }
    if (Is(plugin, "CombatImpact")) {
      if (!target) return 500;
      Frame(45, 110, 30);
      if (Edited("SpellDistortion")) {  // one of the spells with the widest shimmer; the storms cover their own
        target->LaunchEffect(EF_FIREPILLARBOMB, vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
        return 1000;
      }
      if (!*g_setting) {  // swings, plain and critical, and now and then a spell
        if (step % 8 == 7) target->LaunchEffect(EF_FIREWALL, vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
        else Hit(game, self, target->render.accountId, step % 2 ? 9 : 7, 1, step % 2 ? DMG_CRITICAL : DMG_NORMAL);
        return 700;
      }
      // One hit after another, so that a burst, 0.3 s long, is always in view. Their numbers would cover it.
      g_msgEffectShowSpecial = false;
      const bool critical = Edited("Critical");  // its gold star would lie over the ripples
      target->SendMsg(nullptr, AM_MAKE_NUMBER, 7, 0xFFFFFFFFu, critical ? MET_NUMBER_CRITICAL : MET_NUMBER, 0, 0, 0);
      if (EditedAny({"Shockwaves", "Sparks"})) {
        // A ripple bends the picture by an amount that grows with the zoom and fades as it widens, and sparks are thin
        // and brief: as close as the view goes, and around several monsters at once, over the lines of the floor.
        Frame(45, 100, 35);
        if (!step) Ring(game);
        for (CGameActor* actor : world.actors)
          if (actor && actor != target && actor->objectType == NPC_MOB_TYPE)
            actor->SendMsg(nullptr, AM_MAKE_NUMBER, 7, 0xFFFFFFFFu, critical ? MET_NUMBER_CRITICAL : MET_NUMBER, 0, 0, 0);
        return 130;
      }
      return critical ? 400 : 300;
    }
    if (Is(plugin, "DynamicLights")) {
      if (!target) {  // the dark hall has no monster of its own
        preview::Spawn(game, 1002, 22, 20);
        return 100;
      }
      if (*g_setting) {
        Frame(45, Edited("Rim") ? 100 : 170, 28);
        if (Edited("Rim")) return 0;  // the hall's own light draws the edges; a spell would cover them
        // A spell whose light reaches well past itself, onto the floor.
        target->LaunchEffect(EF_STORMGUST, vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
        return 1500;
      }
      Frame(45, 200, 32);
      // Spells whose coloured light reaches the floor around them, often enough that one always burns.
      static constexpr int kSpells[] = {EF_FIREPILLARBOMB, EF_STORMGUST, EF_THUNDERSTORM};
      target->LaunchEffect(kSpells[step % 3], vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
      return 2600;
    }
    if (Is(plugin, "DeathGrayscale")) {
      Village(game, step);
      player.SendMsg(nullptr, step % 2 ? AM_RESURRECTION : AM_DEAD, 0, 0, 0, 0, 0, 0);
      return 1500;  // alive and dead within three seconds: "always" and "when dead" differ only while alive
    }
    if (Is(plugin, "RealTimeShadows")) {
      if (Edited("NormalRadius")) {
        // The slopes of the beach under a low sun, whose shadows show the ground's grid. Repeated as below.
        const auto sky = [&](const char* key, int value) { PanelControl(game, "DayNightCycle.dll", key, value); };
        Frame(45, 260, 40);
        sky("TimeOfDay", 3);
        sky("FixedTime", 720);
        sky("ManualSun", 1);
        sky("SunElevation", 8);
        PanelControl(game, "RealTimeShadows.dll", "Shadows", 100);
        return 520;
      }
      // The edges and contacts of the shadows need a close look; their strength shows on the whole square.
      if (EditedAny({"ShadowSoftness", "Contact", "ShadowQuality"})) {
        // At the edge of the houses' shadow on the paving, at full strength. Repeated: restoring the settings resets it.
        const bool contact = Edited("Contact");  // it acts where things touch the ground: at the torch post in the sun
        Frame(45, contact ? 100 : 150, 40);
        PanelControl(game, "RealTimeShadows.dll", "Shadows", 100);
        // Coarser shadows show as grain in wide, soft edges.
        if (Edited("ShadowQuality")) PanelControl(game, "RealTimeShadows.dll", "ShadowSoftness", 200);
        if (!step && !preview::UserInControl()) Place(game, contact ? 15 : 16, contact ? 21 : 16);
        // Often, as right after a load the plugin may not take them yet; the village keeps its own pace.
        if (step % 5 == 0) Village(game, step / 5);
        return 520;
      }
      Village(game, step);
      return 2600;
    }
    if (Is(plugin, "DayNightCycle")) {
      // Repeated: restoring the settings resets them.
      const auto sky = [&](const char* key, int value) { PanelControl(game, "DayNightCycle.dll", key, value); };
      if (!step && !Edited("TimeOfDay")) Frame(45, 260, 28);  // without the interface, and the hour she told there
      if (EditedAny({"ManualSun", "SunAzimuth", "SunElevation"})) {
        sky("TimeOfDay", 3);
        sky("FixedTime", 720);
        if (!Edited("ManualSun")) sky("ManualSun", 1);  // the direction only counts with it
      } else if (Edited("Skylight")) {
        // Just before sunset: the horizon glows, and dusk has not coloured the light yet.
        sky("TimeOfDay", 3);
        sky("FixedTime", 1130);
      } else if (Edited("TimeOfDay")) {
        // Two of the modes can show the same light at the same moment: she tells the hour the sky shows.
        g_windowMgr.CloseWindow(WID_MINIMAPZOOMWND);
        if (game.playerGaugeWindow) game.SendMsg(MM_TOGGLE_PLAYERGAGE, 0, 0, 0, 0);
        Frame(45, 260, 28, true);
        const HMODULE cycle = GetModuleHandleA("DayNightCycle.dll");
        const auto now = cycle ? reinterpret_cast<int (*)()>(GetProcAddress(cycle, "DayNightCycle_Minute")) : nullptr;
        const int minute = now ? now() : -1;
        char text[40] = "The map's own light";
        if (minute >= 0) std::snprintf(text, sizeof(text), "It is %02d:%02d", minute / 60, minute % 60);
        player.SendMsg(nullptr, AM_CHAT, reinterpret_cast<std::intptr_t>(text), 0, 0, 0, 0, 0);
        if (step % 5 == 0) Village(game, step / 5);
        return 520;
      }
      Village(game, step);
      return 2600;
    }
    if (Is(plugin, "PostProcessing")) {
      if (Edited("Sharpen")) Frame(45, 100, 30);  // the joints of the paving
      if (Edited("LightDiffusion")) {
        // A broad white light before the dark houses for the diffusion to spread: it leaves out all but the brightest,
        // the torches' flames too. The residents stay where they are, and with them the light.
        Frame(45, 300, 22);
        if (!step) Village(game, 0);
        if (CGameActor* actor = world.GetGameActorByAID(kResidents)) {
          // One storm at a time: several would add up and hide what the setting adds.
          actor->SendMsg(nullptr, AM_DELETE_EFFECT, EF_STORMGUST, 0, 0, 0, 0, 0);
          actor->LaunchEffect(EF_STORMGUST, vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
        }
        return 2600;
      }
      Village(game, step);
      if (*g_setting) return 2600;
      // Bright light for the diffusion to spread.
      for (const std::uint32_t resident : {5u, 6u})
        if (CGameActor* actor = world.GetGameActorByAID(kResidents + resident))
          actor->LaunchEffect(EF_LIGHTBOLT, vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
      return 1300;
    }
    if (Is(plugin, "TorchFire")) {
      Frame(45, 300, 12);  // all three flames whole, with the air around them
      return 0;
    }
    if (Is(plugin, "LitWindows")) {
      if (Edited("DuskDelay")) {
        // Dusk from 18:20 to 19:35 in five seconds, a moment of night, then again: the windows light one after another.
        const int moment = static_cast<int>(step % 65);
        PanelControl(game, "DayNightCycle.dll", "FixedTime", 1100 + 75 * (moment < 50 ? moment : 50) / 50);
        return 100;
      }
      if (EditedAny({"Flies", "FlySpeed", "FlySize"})) {
        // Close to the two lit windows of the near house, beside the player.
        Frame(80, 120, 10);
        if (!preview::UserInControl()) Place(game, 23, 24);
      } else if (Edited("Flicker")) {
        Frame(80, 100, 10);  // one window and its light on the ground
        if (!preview::UserInControl()) Place(game, 23, 24);
      }
      return 0;
    }
    if (Is(plugin, "Foliage")) {
      // The panel's strongest wind, so the lean reads at a glance. Repeated: restoring the settings resets it.
      PanelControl(game, "Foliage.dll", "WindStrength", 200);
      return 1000;
    }
    if (Is(plugin, "Trees")) {
      // From above, among the trees: whole crowns, which a low camera cuts off. The light and shades of the leaves need
      // a closer look.
      if (Edited("Volume")) {
        // One crown fills the view: she stands behind its tree, where the camera's line passes through its middle.
        Frame(45, 220, 32);
        if (!preview::UserInControl()) Place(game, 33, 33);
        return 0;
      }
      Frame(45, EditedAny({"LeafLight", "Tints"}) ? 270 : 420, 32);
      if (!preview::UserInControl()) Walk(game, player, 24, 24);
      return 0;
    }
    if (Is(plugin, "AmbientOcclusion")) {
      // The corner of the room: two walls and the floor meet, all in one plain grey that leaves only the shading to see.
      Frame(45, 160, 28);
      if (!preview::UserInControl()) Place(game, 34, 34);
      return 0;
    }
    if (Is(plugin, "Grass")) {
      // The far scene: a street between two meadows 1700 units long. Distance looks along it, to where the blades end.
      if (Edited("Distance")) Frame(0, 480, 16);
      else if (Edited("Flowers")) {
        // Flowers grow in patches: into the middle of one.
        Frame(45, 110, 35);
        if (!preview::UserInControl()) Place(game, 55, 41);
      } else {
        if (EditedAny({"Thin", "GrassAmount"})) Frame(45, 130, 30);
        else Frame(45, 220, 30);
        if (!preview::UserInControl()) Walk(game, player, 54, 24);
      }
      return 0;
    }
    if (Is(plugin, "AmbientParticles")) {
      // The specks float 30 to 120 units over the ground and the view is only some 15 degrees high: from far back and
      // low, it holds a deep slice of that air.
      Frame(0, 700, 10);
      if (!preview::UserInControl()) Place(game, 40, 120);  // far enough from the map's end behind the camera
      return 0;
    }
    if (Is(plugin, "DisableEffects")) {
      g_joking = !*g_setting || EditedAny({"FrostJoke", "Scream"});
      if (g_joking) {
        // The line's balloon belongs to the interface. The minimap and the gauge do too, and have no part in it.
        g_windowMgr.CloseWindow(WID_MINIMAPZOOMWND);
        if (game.playerGaugeWindow) game.SendMsg(MM_TOGGLE_PLAYERGAGE, 0, 0, 0, 0);
        Frame(45, 140, 20, true);
      }
      else if (Edited("RestoreSongs")) Frame(45, 150, 40);
      else if (Edited("Earthquake")) Frame(45, 100, 20);  // the closer, the wider the shake
      if (Edited("Scream")) game.ReceiveSkillUse(DC_SCREAM, 1, self, self, true);
      else if (Edited("Earthquake")) {
        SetOption(TT_QUAKE_ON_OFF, true);
        preview::Quake(game, 2000);
        return 2600;
      } else if (Edited("Blindness")) {
        player.SendMsg(nullptr, AM_STATUS_CHANGE, EFST_HANDICAPSTATE_DEEPBLIND, step % 2 == 0, 0, 0, 0, 0);
      } else if (Edited("Hallucination")) {
        player.SendMsg(nullptr, AM_STATUS_CHANGE, EFST_ILLUSION, step % 2 == 0, 0, 0, 0, 0);
      } else if (Edited("RestoreSongs")) {
        int column, row;
        game.WorldCell(player.placement.position.x, player.placement.position.z, column, row);
        // A song covers the cells around its singer, one unit each.
        for (int i = 0; i < 25; ++i) SongUnit(game, column + i % 5 - 2, row + i / 5 - 2, i);
        return 0;
      } else game.ReceiveSkillUse(BA_FROSTJOKE, 1, self, self, true);
      return 4000;
    }
    if (Is(plugin, "Auras")) {
      Frame(45, 130, 20);
      if (Edited("CostumeAuras")) {
        const int effect = kFirstCostumeAura + static_cast<int>(step % kCostumeAuraCount);
        if (step) Hat(self, effect == kFirstCostumeAura ? kFirstCostumeAura + kCostumeAuraCount - 1 : effect - 1, false);
        Hat(self, effect, true);
        return 3000;
      }
      if (Edited("AuraLimits")) {
        const HMODULE auras = GetModuleHandleA("Auras.dll");
        const auto example = auras ? reinterpret_cast<AuraLimit>(GetProcAddress(auras, "PreviewAuraLimitV1")) : nullptr;
        int job, level;
        if (!example || !example(&job, &level)) job = 4054, level = 150;  // no rule: a Rune Knight under the game's own
        int column, row;
        game.WorldCell(player.placement.position.x, player.placement.position.z, column, row);
        game.SpawnStandingPc(kAuraGid, job, static_cast<short>(column + 2), static_cast<short>(row), 0, 1, 0, 0, 0, 0, 0, 0, 0, "Aura");
        if (CGameActor* actor = world.GetGameActorByAID(kAuraGid)) {
          actor->characterLevel = static_cast<std::uint16_t>(level);
          actor->UpdateMaxLevelAura();
        }
        return 0;
      }
      player.SendMsg(nullptr, AM_MAKE_LEVEL99_EFFECT, 0, 0, 0, 0, 0, 0);
      return 0;
    }
    if (Is(plugin, "HatEffectDepth")) {
      // Baphomet between the camera and the moon beside the player: depth tested, the moon stays behind it.
      int column, row;
      game.WorldCell(player.placement.position.x, player.placement.position.z, column, row);
      Frame(45, 110, 20);
      if (!preview::Spawn(game, 1039, column - 1, row - 2)) return 0;
      Hat(self, EF_MOONSTAR, true);
      return 0;
    }
    if (Is(plugin, "EnhancedWater")) {
      // The bay (scripts/preview_room.py): beach at the spawn, sea plants from cell 21, the boat near cell 28.
      if (Edited("Wakes") || !*g_setting) {
        Frame(45, *g_setting ? 150 : 240, 30);
        if (!preview::UserInControl()) Walk(game, player, step % 2 ? 21 : 24, step % 2 ? 24 : 21);
        return 1500;
      }
      // A live edit keeps the player where the last setting's scene left her: each scene has its own place.
      int x = 20, y = 20;
      if (Edited("Floating")) {
        // As close as the camera goes, the boat beside her. Placed, as a walk still moves the camera, and again until
        // the walk of the scene before has ended.
        Frame(45, 100, 16);
        if (!preview::UserInControl()) Place(game, 27, 30);
        return step < 5 ? 250 : 0;
      } else if (Edited("SeaPlants")) {
        Frame(45, 100, 35);  // between the two seaweeds
        x = 25, y = 22;
      } else if (Edited("Refraction")) {
        // Waves do the bending, and the pool is calm: its strongest ripples, over the straight lines of the bed. She
        // stands still, as her wake would hide them. Repeated: restoring the settings resets the ripples.
        Frame(45, 110, 50);
        PanelControl(game, "EnhancedWater.dll", "Ripples", 200);
        if (!step && !preview::UserInControl()) Place(game, 25, 25);
        return 700;
      } else if (Edited("Caustics")) {
        Frame(45, 100, 55);  // the coral on the bed shows the bending
        x = 22, y = 24;
      } else if (EditedAny({"Glints", "Ripples"})) {
        Frame(225, 110, 45);  // towards the sun, at its own height: its mirror image, broken by the ripples, lies in view
        x = y = 23;
      } else Frame(45, 200, 35);
      if (!preview::UserInControl()) Walk(game, player, x, y);
      return 0;
    }
    if (Is(plugin, "Critters")) {
      // The creatures are a few units across.
      if (Edited("Embers")) {
        // All the flames whole and upright, with the dark air above them. Closer or from higher, the game's flame
        // leans out of its bowl.
        Frame(45, 300, 12);
      }
      else if (EditedAny({"Pollen", "PollenAmount"})) Frame(45, 110, 60);
      else if (Edited("Underwater")) Frame(45, 220, 16);
      else if (Edited("Splashes")) Frame(45, 100, 24);
      else if (Edited("Dragonflies")) Frame(45, 100, 24);  // close, their wings readable against the water behind her
      else Frame(45, 120, 35);
      if (!Edited("Splashes") || preview::UserInControl()) return 0;
      // Pool bed cells 22..29 surround the dry centre 18..21 (scripts/preview_room.py).
      // Back and forth in the water itself: every stride splashes.
      Walk(game, player, step % 2 ? 23 : 27, step % 2 ? 25 : 23);
      return 700;
    }
    return 0;
  }
}

namespace preview {
  bool InstallGraphicsDemo(const RoHostApi* host) {
    RestoreOptions();
    g_screenShakeDuration = 0;  // hallucination and blindness outlive their world
    g_screenShakeMode = 0;
    g_msgEffectShowSpecial = true;
    g_joking = false;
    static const bool answering = ro::Hook(host, &CConnection::Send, &Server::Answer, g_send, "PreviewScene");
    if (!answering) return false;
    if (GetEnvironmentVariableA("RO_PREVIEW_SETTING", g_setting, sizeof(g_setting)) >= sizeof(g_setting)) g_setting[0] = 0;
    return true;
  }

  void GraphicsDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs) {
    static unsigned last, next, step;
    if (elapsedMs < last) {  // the scene restarted
      next = step = 0;
      g_frame.set = false;
    }
    last = elapsedMs;
    if (g_mouse.x < 0) g_groundOverlaySkip = 1;  // the game leaves its cell cursor where the mouse last was
    if (g_frame.set && elapsedMs < kFrameMs) Frame(g_frame.rotation, g_frame.distance, g_frame.tilt, g_frame.hud);
    if (!mode->scene || !mode->scene->player || next == UINT_MAX || elapsedMs < next) return;
    // Let the sparring and combat timelines place their target first.
    if (!step && elapsedMs < 600) return;
    const unsigned delay = Event(*mode, plugin, step);
    next = delay ? elapsedMs + delay : UINT_MAX;
    ++step;
  }
}
