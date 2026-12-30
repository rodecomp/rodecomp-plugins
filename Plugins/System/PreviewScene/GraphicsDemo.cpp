// In-scene events for Graphics previews. Every event goes through the client's own receivers or actor messages, so
// the provider under preview sees exactly what a server packet would produce. RO_PREVIEW_SETTING selects the event
// that displays the edited setting; without one each plugin cycles through its representative events.
#include "GraphicsDemo.h"
#include "CameraDemo.h"
#include "Combat.h"
#include "LiveInfo.h"
#include "PerformanceDemo.h"
#include "ProviderApi.h"
#include "RoPlugin.h"
#include "ScreenshotDemo.h"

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
#include "Contents/Guild/GuildInfo.h"
#include "Contents/Jobs/JobId.h"
#include "Contents/Jobs/JobInheritance.h"
#include "Contents/Items/ItemDescription.h"
#include "Contents/Items/ItemId.h"
#include "Contents/Items/WeaponType.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/Skills/SkillUnitId.h"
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
  constexpr std::uint32_t kGroundUnit = 0x7f000030;
  constexpr int kAppleOfIdun = 170;  // its ground unit, which SkillUnitId.h does not name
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
    float side, lift;
    bool hud, set;
  } g_frame;
  constexpr unsigned kFrameMs = 2000;
  // side, lift: where the view looks, in units to the right of the player's feet and above them.
  void Frame(unsigned rotation, unsigned distance, unsigned tilt, float side = 0.0f, float lift = 0.0f, bool hud = false) {
    if (preview::UserHasView()) return;
    g_frame = {rotation, distance, tilt, side, lift, hud, true};
    using SetView = bool (*)(unsigned, unsigned, unsigned, bool);
    const HMODULE scene = GetModuleHandleA("BenchmarkScene.dll");
    const auto view = scene ? reinterpret_cast<SetView>(GetProcAddress(scene, "BenchmarkScene_ViewV1")) : nullptr;
    if (view) view(rotation, distance, tilt, hud);
    using SetAim = void (*)(float, float);
    const auto aim = scene ? reinterpret_cast<SetAim>(GetProcAddress(scene, "BenchmarkScene_AimV1")) : nullptr;
    if (aim) aim(side, lift);
  }

  // The monster preview::Spawn placed. By its ID: the list can still hold vanishing ones, and others of the scene.
  CGameActor* Target(CWorld& world) { return world.GetGameActorByAID(preview::kMonsterGid); }

  // The player's Poring, on a fixed cell. For step 0: the scene's own timeline may not have placed one yet, and a client
  // that waited for it would play other steps than the one beside it.
  CGameActor* Opponent(CGameMode& game, int x, int y) {
    return preview::Spawn(game, 1002, x, y) ? Target(*game.scene) : nullptr;
  }

  void Hit(CGameMode& game, std::uint32_t source, std::uint32_t target, int damage, std::int16_t count, unsigned char type) {
    game.ReceiveActorAction(source, target, g_session.GetServerTime(), 480, 288, damage, count, type, 0, 0);
  }

  // ZC_NOTIFY_SKILL: the multi-hit skill message whose extra hits SkillAttackAnimation answers.
  void SkillHit(CGameMode& game, std::uint32_t source, std::uint16_t skill, std::uint32_t target, int damage, std::int16_t hits) {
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
    packet.aid = source;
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

  // A weapon, by its item, in a character's hand. On the actor only: the session's look would go into the recordings
  // of the scenes after this one. Workers without the item tables (RO_PREVIEW_ITEMS) learn the item's kind here.
  void Weapon(CPc& pc, int item, WeaponType kind) {
    ITEM_DESC& description = EnsureItemDescription(item, g_itemDescriptions);
    if (!description.viewId) description.viewId = kind;
    pc.SetSprWeapon2(item);
  }

  // As CGameMode::ReceiveSpriteChange2 does for LOOK_BASE and LOOK_HAIR, on the actor only.
  void Dress(CPc& pc, int job, int head) {
    if (pc.GetEffectiveJob(-1) == job && pc.bodyCostume == job) return;
    pc.sex = SEX_MALE;
    pc.bodyCostume = job;  // the job whose body and weapon are drawn
    pc.SetActorJob(job);
    pc.SetSprHead(head);
    pc.SetImfFileName();
    pc.SetHeadPaletteName();
    pc.SetBodyPaletteName();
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
  // on one. Hair and clothes palettes give the square strong, different colours; bodies have only 0 to 4, and the game
  // ends on a missing one.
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
    {JT_WIZARD, 12, 4, 0, 0, 27, 13, 24, 12},
    {JT_HUNTER, 3, 2, 0, 1, 13, 26, 13, 22},
    {1113, 0, 0, 0, 0, 25, 17, 25, 17},  // Drops, the knight's target
    {1002, 0, 0, 0, 0, 22, 14, 18, 15},  // Poring
    {1031, 0, 0, 0, 0, 14, 20, 17, 18},  // Poporing
    {1242, 0, 0, 0, 0, 21, 24, 24, 21},  // Marin
    {1063, 0, 0, 0, 0, 29, 10, 26, 10},  // Lunatic
    {1049, 0, 0, 0, 0, 11, 28, 11, 25},  // Picky
    {1014, 0, 0, 0, 0, 18, 27, 18, 27},  // Spore
  };

  void SpawnResident(CGameMode& game, std::uint32_t aid, const Resident& r) {
    const bool monster = g_session.IsMonsterClass(r.job);
    // Replay position: 10 bits each for x and y, then four for the facing direction.
    const unsigned char posDir[] = {static_cast<unsigned char>(r.x >> 2), static_cast<unsigned char>(((r.x & 3) << 6) | (r.y >> 4)),
                                    static_cast<unsigned char>(((r.y & 15) << 4) | 4)};
    game.SpawnStateActor(monster ? NPC_MOB_TYPE : PC_TYPE, aid, monster ? 0 : aid, 260, 0, 0, 0, r.job, r.head, r.weapon, 0, 0, 0,
                         r.palette, r.palette, 0, 0, 0, 0, 0, 0, 0, r.sex, posDir, 1, 1, PCSTATE_STAND, 1, 0, -1, -1, 0, "",
                         monster ? 0 : r.job);  // the job whose body is drawn
  }

  // The casts are written for a map whose middle cell is 20; `middle`: this one's.
  template<std::size_t N>
  void Residents(CGameMode& game, const Resident (&cast)[N], unsigned step, short middle) {
    for (std::size_t i = 0; i < N; ++i) {
      Resident r = cast[i];
      for (short* cell : {&r.x, &r.y, &r.toX, &r.toY}) *cell += middle - 20;
      const auto aid = kResidents + static_cast<std::uint32_t>(i);
      if (!step) {
        SpawnResident(game, aid, r);
      } else if (r.x != r.toX || r.y != r.toY) {
        if (CGameActor* actor = game.scene->GetGameActorByAID(aid)) Walk(game, *actor, step % 2 ? r.toX : r.x, step % 2 ? r.toY : r.y);
      }
    }
  }

  void Village(CGameMode& game, unsigned step, short middle = 40) {
    Residents(game, kVillage, step, middle);
    if (step) Hit(game, kResidents, kResidents + 4, 120, 1, DMG_NORMAL);
  }

  // RealTimeShadows': on the sunny paving before the houses' shade, each with a shadow of its own.
  constexpr Resident kSunlit[] = {
    {JT_KNIGHT, 5, 3, 0, 1, 12, 18, 12, 18}, {JT_PRIEST, 9, 1, 0, 0, 17, 12, 17, 12}, {JT_HUNTER, 3, 2, 0, 1, 10, 21, 10, 21},
    {JT_WIZARD, 12, 4, 0, 0, 21, 10, 21, 10},
    {1002, 0, 0, 0, 0, 13, 15, 13, 15},  // Poring
    {1031, 0, 0, 0, 0, 16, 14, 16, 14},  // Poporing
  };

  // SpriteDepth's: on both sides of the player, each behind a clump of reeds.
  constexpr Resident kReeds[] = {
    {JT_KNIGHT, 5, 3, 0, 1, 17, 23, 17, 23}, {JT_PRIEST, 9, 1, 0, 0, 23, 17, 23, 17},
    {JT_WIZARD, 12, 4, 0, 0, 20, 23, 20, 23}, {JT_HUNTER, 3, 2, 0, 1, 23, 20, 23, 20},
    {1002, 0, 0, 0, 0, 17, 20, 17, 20},  // Poring
    {1031, 0, 0, 0, 0, 20, 17, 20, 17},  // Poporing
    {1063, 0, 0, 0, 0, 15, 21, 15, 21},  // Lunatic
    {1014, 0, 0, 0, 0, 21, 15, 21, 15},  // Spore
  };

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

  void GroundUnit(CGameMode& game, int type, int x, int y, unsigned index) {
#pragma pack(push, 1)
    struct {
      std::int16_t id = 0x11f, length = 0x13;
      std::uint32_t aid = kGroundUnit, owner;
      std::int16_t x, y;
      unsigned char type;
      signed char level = 5;
      unsigned char visible = 1;
    } packet;
#pragma pack(pop)
    packet.aid += index;
    packet.owner = g_session.m_aid;
    packet.x = static_cast<std::int16_t>(x);
    packet.y = static_cast<std::int16_t>(y);
    packet.type = static_cast<unsigned char>(type);
    game.ReceiveGroundSkill8(reinterpret_cast<const unsigned char*>(&packet));
  }

  // A Fire Wall across the view (yaw 45) through a cell. It burns without a pause, unlike a cast spell.
  void FireWall(CGameMode& game, int x, int y, int reach) {
    for (int i = -reach; i <= reach; ++i) GroundUnit(game, UNT_FIREWALL, x + i, y - i, i + reach);
  }

  // The elements a weapon can have, with the endow that gives it. Fire, water, wind and earth first.
  struct Element {
    int status;
    const char* name;
  };
  constexpr Element kElements[] = {
    {EFST_PROPERTYFIRE, "@element.fire"},       {EFST_PROPERTYWATER, "@element.water"}, {EFST_PROPERTYWIND, "@element.wind"},
    {EFST_PROPERTYGROUND, "@element.earth"},    {EFST_ASPERSIO, "@element.holy"},       {EFST_PROPERTYDARK, "@element.shadow"},
    {EFST_ENCHANTPOISON, "@element.poison"},
  };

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
      enum { HitE, CriticalE, TotalE, RedE, BlueE, HealE, SpE };
      int kind = HitE;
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
      const bool style = !*g_setting || Edited("Style");
      Frame(45, style ? 290 : 200, 28);
      // The manager's picture is wide and short, and the numbers keep their size at any distance: one row low in the
      // view, each half the mirror of the other, with a wounded ally towards the middle and a monster outside.
      static constexpr Resident kFight[] = {
        {JT_KNIGHT, 5, 0, 0, 1, 15, 20, 15, 20},
        {JT_KNIGHT, 5, 0, 0, 1, 20, 15, 20, 15},
        {1002, 0, 0, 0, 0, 11, 24, 11, 24},
        {1002, 0, 0, 0, 0, 24, 11, 24, 11},
      };
      // Alone, a little to the left: a new number is wide, and drifts to the right.
      static constexpr Resident kAlone = {1002, 0, 0, 0, 0, 19, 21, 19, 21};
      // The scene script's own monster has no place here, and the script can put it back when it starts over.
      if (target) target->SendMsg(nullptr, AM_OUTOFSIGHT, 0, 0, 0, 0, 0, 0);
      if (!step) {
        if (style) for (std::size_t i = 0; i < std::size(kFight); ++i) SpawnResident(game, kResidents + static_cast<std::uint32_t>(i), kFight[i]);
        else SpawnResident(game, kResidents + 2, kAlone);
      }
      target = world.GetGameActorByAID(kResidents + 2);
      if (!target) return 0;
      if (!style) {
        // The edited kind of number, often enough that a fresh one is always in view.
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
      // Damage on the monsters and, at the same moment, a heal on the allies with the SP regeneration tick right after:
      // the stacking of two close recovery numbers is visible. The Style setting keeps to one kind of hit.
      if (step % 3 == 0) {
        for (const std::uint32_t aid : {kResidents + 2, kResidents + 3}) {
          CGameActor* monster = world.GetGameActorByAID(aid);
          if (!monster) continue;
          switch (Edited("Style") ? 0 : step / 3 % 4) {
          case 0: monster->SendMsg(nullptr, AM_MAKE_NUMBER, 1357, 0xFFFFFFFFu, MET_NUMBER_CRITICAL, 0, 0, 0); break;
          case 1: monster->SendMsg(nullptr, AM_MAKE_NUMBER, 1248, 0xFFFFFFFFu, MET_NUMBER, 0, 0, 0); break;
          case 2: monster->SendMsg(nullptr, AM_MAKE_NUMBER, 864, 0xFFFFFF00u, MET_NUMBER_TOTAL, 0, 0, 0); break;
          case 3: monster->SendMsg(nullptr, AM_MAKE_NUMBER, 8642, 0xFF1E90FFu, MET_NUMBER, 0, 0, 0); break;
          }
        }
        return 250;
      }
      for (const std::uint32_t ally : {kResidents, kResidents + 1})
        if (CGameActor* actor = world.GetGameActorByAID(ally)) Recovery(*actor, step % 3 == 1 ? 246 : 35, step % 3 == 2);
      if (step % 3 == 1) return 150;
      return !Edited("Style") && step / 3 % 4 == 2 ? 1700 : 1300;  // the damage has just faded; a total stays longer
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
      if (!step) target = Opponent(game, 22, 20);
      if (!target) return 0;
      Frame(45, 160, 26);
      g_msgEffectShowSpecial = false;  // the numbers of nine hits would cover the casters, whose moves this is about
      const bool vulcan = Edited("ArrowVulcan") || (!Edited("SonicBlow") && step % 2);
      // The player and a caster on either side, each with a monster.
      static constexpr Resident kCasters[] = {
        {JT_ASSASSIN, 5, 0, 0, 1, 17, 23, 17, 23}, {1002, 0, 0, 0, 0, 19, 23, 19, 23},
        {JT_ASSASSIN, 5, 0, 0, 1, 23, 17, 23, 17}, {1002, 0, 0, 0, 0, 25, 17, 25, 17},
      };
      if (!step)
        for (std::size_t i = 0; i < std::size(kCasters); ++i) SpawnResident(game, kResidents + static_cast<std::uint32_t>(i), kCasters[i]);
      // The jobs that have these skills, with the weapon each skill needs.
      const auto cast = [&](CPc& caster, std::uint32_t victim) {
        Dress(caster, vulcan ? JT_BARD_H : JT_ASSASSIN, 5);
        if (vulcan) Weapon(caster, ITEMID_VIOLIN, W_MUSICAL);
        else Weapon(caster, ITEMID_KATAR, W_KATAR);
        SkillHit(game, caster.render.accountId, vulcan ? CG_ARROWVULCAN : AS_SONICBLOW, victim, vulcan ? 9000 : 16000, vulcan ? 9 : 8);
      };
      cast(player, target->render.accountId);
      for (const std::uint32_t aid : {kResidents, kResidents + 2})
        if (CGameActor* caster = world.GetGameActorByAID(aid)) cast(static_cast<CPc&>(*caster), aid + 1);
      preview::LiveInfo("skill.shown", vulcan ? "@skill.arrowvulcan" : "@skill.sonicblow");
      return 2600;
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
    if (Is(plugin, "ScreenshotQuality")) {
      // The square with its people: outlines, flat colours and fine textures, where low quality shows.
      Frame(45, 200, 24);
      if (!step) {
        Village(game, 0);
        return 300;
      }
      preview::TakePicture();
      return 0;
    }
    // With an enlarged detail: the scaled pixels are too fine to compare at their own size.
    if (Is(plugin, "Upscaler")) {
      if (Edited("World")) {
        // Right up to the fruit stall: its small painted textures are enlarged several times.
        if (!step && !preview::UserInControl()) Place(game, 47, 42);
        Frame(65, 100, 14);  // past the torch post
        if (!step) return 300;
        preview::TakePicture(-0.30f, 0.31f);  // the painted melons
        return 0;
      }
      Frame(45, 100, 14);  // both enlarge: the characters, and the house behind them
      if (!step) {
        Village(game, 0);
        return 300;
      }
      preview::TakePicture();
      return 0;
    }
    if (Is(plugin, "Antialiasing")) {
      // The corner of two timber houses: beams, boards and window bars at shallow angles, where the stair steps are
      // longest, in both halves of the picture. She stands beside its middle, where the divider starts.
      Frame(45, 140, 10, 3.0f, 16.0f);
      if (!step) return 300;
      preview::TakePicture(-0.456f, 0.087f);  // a slanted beam before the roof tiles
      return 0;
    }
    if (Is(plugin, "StableModelDepth")) {
      // The pieces of the wall overlap (scripts/preview_room.py). Their shared fronts flicker in a moving view: rocked
      // by ten degrees each way.
      // The spacing only counts while the models are separated. Repeated: restoring the settings resets it.
      if (Edited("Spacing")) PanelControl(game, "StableModelDepth.dll", "SeparateModels", 1);
      if (preview::UserInControl()) return 100;
      if (!step) Place(game, 24, 25);
      const unsigned phase = step % 40;
      Frame((350 + (phase < 20 ? phase : 40 - phase)) % 360, 100, 10, 0.0f, 12.0f);
      return 100;
    }
    if (Is(plugin, "SpriteDepth")) {
      // Among tall reeds (scripts/preview_room.py): upright, everyone is behind the stalks in front of them.
      Frame(45, 130, 26);
      if (!step) Residents(game, kReeds, 0, 40);
      return 0;
    }
    if (Is(plugin, "WeatherEffects")) {
      Frame(45, 330, 9);  // low: the haze needs distance, and rain and snow need air to fall through
      if (!Edited("Weather")) {
        // Off by default, where nothing shows: one weather after another, or for its strength one that fills the view.
        static constexpr int kShown[] = {6, 3, 5, 7, 9};  // Rain, Sunset, Fog, Snow, Moonlight
        using GraphicsSetting = bool (*)(const char*, const char*, int, bool);
        const HMODULE core = GetModuleHandleA("GraphicsCore.dll");
        const auto set = core ? reinterpret_cast<GraphicsSetting>(GetProcAddress(core, "PreviewGraphicsV1")) : nullptr;
        if (set) set(plugin, "Weather", kShown[*g_setting ? 0 : step / 2 % std::size(kShown)], false);
      }
      Village(game, step, 64);
      return 2600;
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
        Weapon(player, ITEMID_ROD, W_STAFF);  // the glow redraws the weapon layer: it reads best on dark wood
        player.SendMsg(nullptr, AM_STATUS_CHANGE, EFST_MAGICPOWER, 1, 0, 0, 0, 0);
        const vector3d& at = player.placement.position;
        player.Face(at.x + 10.0f, at.z - 10.0f);
      }
      // The game draws a weapon only in the ready and attack poses, not in the idle one a walk ends in.
      if (player.render.animation == SPRITE_ACTION_STAND) player.SetAction(SPRITE_ACTION_ATTACKWAIT, 4, MT_LOOP);
      return 500;
    }
    if (Is(plugin, "WeaponTrails")) {
      if (!step) target = Opponent(game, 22, 20);
      if (!target) return 0;
      SetOption(TT_MISS_EFFECT_ON_OFF, false);
      g_msgEffectShowSpecial = false;  // nor the misses of the scene before
      // One slow swing after another, all missing: no number and no hit effect over the trail. With a mace: the game
      // draws a broad white slash of its own for blades, right over the trail.
      const auto swing = [&](CPc& pc, std::uint32_t victim) {
        Dress(pc, JT_KNIGHT, 5);
        Weapon(pc, ITEMID_CLUB, W_MACE);
        game.ReceiveActorAction(pc.render.accountId, victim, g_session.GetServerTime(), 1800, 288, 0, 1, DMG_NORMAL, 0, 0);
      };
      const bool tint = Edited("ElementalTint");
      // The player between two knights, each with a monster. All swing with one element after another, two swings each;
      // the setting's scene shows three elements at once instead.
      static constexpr Resident kKnights[] = {
        {JT_KNIGHT, 5, 0, 0, 1, 18, 22, 18, 22}, {1002, 0, 0, 0, 0, 20, 22, 20, 22},
        {JT_KNIGHT, 5, 0, 0, 1, 22, 18, 22, 18}, {1002, 0, 0, 0, 0, 24, 18, 24, 18},
      };
      if (!step)
        for (std::size_t i = 0; i < std::size(kKnights); ++i) SpawnResident(game, kResidents + static_cast<std::uint32_t>(i), kKnights[i]);
      const Element& element = kElements[tint ? 0 : step / 2 % std::size(kElements)];
      if (tint ? !step : step % 2 == 0) {
        const auto endow = [&](std::uint32_t aid, const Element& given) {
          for (const Element& other : kElements)
            if (&other != &given) game.ApplyStatusChange(aid, 0, other.status, 0, 0, 0, 0, 0, 0);
          game.ApplyStatusChange(aid, 1, given.status, 600000, 0, 0, 0, 0, 600000);
        };
        endow(self, element);
        endow(kResidents, tint ? kElements[1] : element);
        endow(kResidents + 2, tint ? kElements[2] : element);
      }
      if (player.skillEffect) {  // no icon of the status at the edge of the screen: neither a new column nor the last one
        player.skillEffect->count = 0;
        if (!player.skillEffect->stateCnt) player.skillEffect->stateCnt = 1;
        player.skillEffect->SendMsg(nullptr, AM_CHILD_DEAD, 100, 0, 0);
      }
      preview::LiveInfo("weapon.element", tint ? "@element.three" : element.name);
      Frame(45, 145, 38);
      for (const std::uint32_t aid : {kResidents, kResidents + 2})
        if (CGameActor* knight = world.GetGameActorByAID(aid)) swing(static_cast<CPc&>(*knight), aid + 1);
      swing(player, target->render.accountId);
      return 750;
    }
    if (Is(plugin, "CombatImpact")) {
      if (!step) Opponent(game, 22, 20);
      Frame(45, 110, 30);
      if (Edited("SpellDistortion")) {
        // A Fire Wall burns steadily, and leaves the air above it free. Behind it, people and the straight lines of the
        // walls.
        static constexpr Resident kBehind[] = {
          {JT_KNIGHT, 5, 3, 0, 1, 34, 30, 34, 30},
          {JT_PRIEST, 9, 1, 0, 0, 30, 34, 30, 34},
        };
        Frame(45, 150, 12);
        if (!step && !preview::UserInControl()) Place(game, 32, 32);
        for (std::size_t i = 0; i < std::size(kBehind); ++i)
          SpawnResident(game, kResidents + static_cast<std::uint32_t>(i), kBehind[i]);
        FireWall(game, 28, 28, 3);
        preview::LiveInfo("impact.look", "@impact.haze");
        return 0;
      }
      // One hit after another, so that a burst, 0.3 s long, is always in view. Their numbers would cover it.
      g_msgEffectShowSpecial = false;
      // The gold star of a critical hit would lie over the ripples and the sparks. Together, every other hit has one.
      const bool critical = Edited("Critical") || (!*g_setting && step % 2);
      // A ripple bends the picture by an amount that grows with the zoom and fades as it widens, and sparks are thin
      // and brief: as close as the view goes, and around several monsters at once, over the lines of the floor.
      Frame(45, 100, 35);
      if (!step) {
        Ring(game);
        if (!*g_setting) FireWall(game, 25, 25, 2);  // with a spell's shimmer behind them
      }
      for (CGameActor* actor : world.actors)
        if (actor && actor->objectType == NPC_MOB_TYPE)
          actor->SendMsg(nullptr, AM_MAKE_NUMBER, 7, 0xFFFFFFFFu, critical ? MET_NUMBER_CRITICAL : MET_NUMBER, 0, 0, 0);
      return EditedAny({"Shockwaves", "Sparks"}) ? 130 : 260;
    }
    if (Is(plugin, "DynamicLights")) {
      Dress(player, JT_ASSASSIN, 7);  // for both settings, so that neither keeps the clothes of the other
      if (Edited("Rim")) {
        // The hall's own light draws the edges; a spell would cover them. Seen with that light from the side, on dark
        // clothes.
        static constexpr Resident kDark[] = {
          {JT_ASSASSIN, 7, 0, 0, 1, 19, 19, 19, 19},
          {JT_WIZARD, 12, 0, 0, 1, 21, 21, 21, 21},
        };
        Frame(315, 100, 14);
        for (std::size_t i = 0; i < std::size(kDark); ++i) SpawnResident(game, kResidents + static_cast<std::uint32_t>(i), kDark[i]);
        preview::LiveInfo("light.look", "@light.edges");
        return 0;
      }
      // In the corner of the hall, a fire before each of its walls: the light falls on them and on the floor. Fire Wall
      // burns all the time, so its light is there at any moment a value is compared.
      Frame(45, 200, 24);
      if (!step && !preview::UserInControl()) Place(game, 31, 31);
      GroundUnit(game, UNT_FIREWALL, 36, 30, 0);
      GroundUnit(game, UNT_FIREWALL, 30, 36, 1);
      preview::LiveInfo("light.look", "@light.ground");
      return 0;
    }
    if (Is(plugin, "DeathGrayscale")) {
      if (!step && !preview::UserInControl()) Place(game, 46, 46);
      Frame(45, 240, 16, 6.0f, 8.0f);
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
        if (!step && !preview::UserInControl()) Place(game, contact ? 35 : 36, contact ? 41 : 36);
        // Often, as right after a load the plugin may not take them yet; the village keeps its own pace.
        if (step % 5 == 0) Village(game, step / 5);
        return 520;
      }
      Frame(45, 180, 24, 0.0f, 14.0f);
      if (!step) {
        if (!preview::UserInControl()) Place(game, 35, 35);
        Residents(game, kSunlit, 0, 40);
      }
      return 0;
    }
    if (Is(plugin, "DayNightCycle")) {
      // Repeated: restoring the settings resets them.
      const auto sky = [&](const char* key, int value) { PanelControl(game, "DayNightCycle.dll", key, value); };
      if (!step && !Edited("TimeOfDay")) Frame(45, 260, 28);
      if (EditedAny({"ManualSun", "SunAzimuth", "SunElevation"})) {
        sky("TimeOfDay", 3);
        sky("FixedTime", 720);
        if (!Edited("ManualSun")) sky("ManualSun", 1);  // the direction only counts with it
      } else if (Edited("Skylight")) {
        // Just before sunset: the horizon glows, and dusk has not coloured the light yet.
        sky("TimeOfDay", 3);
        sky("FixedTime", 1130);
      } else if (Edited("TimeOfDay")) {
        // Two of the modes can show the same light at the same moment: the hour the sky shows tells them apart.
        Frame(45, 260, 28);
        const HMODULE cycle = GetModuleHandleA("DayNightCycle.dll");
        const auto now = cycle ? reinterpret_cast<int (*)()>(GetProcAddress(cycle, "DayNightCycle_Minute")) : nullptr;
        const int minute = now ? now() : -1;
        char text[24] = "@daytime.map";
        if (minute >= 0) std::snprintf(text, sizeof(text), "%02d:%02d", minute / 60, minute % 60);
        preview::LiveInfo("daytime", text);
        if (step % 5 == 0) Village(game, step / 5);
        return 520;
      }
      Village(game, step);
      return 2600;
    }
    if (Is(plugin, "SmartEffects")) {
      Frame(45, 240, 16);
      if (!step) {
        Village(game, 0);
        if (EditedAny({"CrowdMode", "CrowdRadius"})) {
          for (int i = 0; i < 13; ++i) {
            const short x = short(34 + (i % 7) * 2), y = short(36 + (i / 7) * 8);
            SpawnResident(game, kResidents + 32 + i, {JT_KNIGHT, 5, 0, 0, 1, x, y, x, y});
          }
        }
        // The bystander joins the group whose setting is edited. Cleared first: scenes share one process.
        g_session.ClearPartyMembers();
        g_guildInfo.ClearMembers();
        if (Edited("Party")) {
          MessengerMember member;
          member.accountId = kResidents + 1;
          member.characterId = 0;
          member.name = "Priest";
          member.map = "prontera.gat";
          member.leader = member.offline = 0;
          member.job = JT_PRIEST;
          member.level = 99;
          g_session.AddPartyMember(member);
        } else if (Edited("Guild")) {
          GuildInfo::Member member{};
          member.accountId = kResidents + 1;
          g_guildInfo.AddMember(member);
        }
      }
      if (EditedAny({"DimLevelAuras", "LevelAurasPercent"})) {
        player.SendMsg(nullptr, AM_MAKE_LEVEL99_EFFECT, 0, 0, 0, 0, 0, 0);
        if (auto* priest = world.GetGameActorByAID(kResidents + 1))
          priest->SendMsg(nullptr, AM_MAKE_LEVEL99_EFFECT, 0, 0, 0, 0, 0, 0);
        return 0;
      }
      if (EditedAny({"DimFootprints", "FootprintsPercent"})) {
        // Footprint resources are selected by the equipped costume in the client.
        // Do not substitute an unrelated spell or guess a server-specific item ID.
        if (step) Village(game, step);
        return 2600;
      }
      if (EditedAny({"DimGround", "GroundPercent"})) {
        if (auto* wizard = world.GetGameActorByAID(kResidents + 2)) {
          const int skill[] = {WZ_STORMGUST, 0, 40, 40, 1};
          wizard->PlayGroundSkillEffect(0, skill, 0, 0);
        }
        return 6000;
      }
      if (EditedAny({"DimEquipment", "EquipmentPercent"})) {
        // The village knight has a sword and a nearby target. A miss isolates the slash.
        game.ReceiveActorAction(kResidents, kResidents + 4, g_session.GetServerTime(), 950, 288, 0, 1, DMG_NORMAL, 0, 0);
        return 1250;
      }
      // Compare the same effect on both actors, including when its category is disabled.
      int effect = EF_BLESSING;
      if (EditedAny({"DimHits", "HitsPercent"})) effect = EF_HOLYCROSS;
      else if (EditedAny({"DimHealing", "HealingPercent"})) effect = EF_HEAL;
      else if (EditedAny({"DimLevelUp", "LevelUpPercent"})) effect = EF_LVUP;
      else if (EditedAny({"DimAuras", "AurasPercent"})) effect = EF_LKCONCENTRATION;
      else if (EditedAny({"DimCrafting", "CraftingPercent"})) effect = EF_REFINEOK;
      else if (EditedAny({"DimDebuffs", "DebuffsPercent"})) effect = EF_LEXDIVINA;
      else if (EditedAny({"DimTints", "TintsPercent"})) effect = EF_BLUELIGHTBODY;
      else if (EditedAny({"DimAfterimages", "AfterimagesPercent"})) effect = EF_BUNSINJYUTSU2;
      auto show = [effect](CGameActor& subject) {
        // These status effects normally last until the server removes them.
        if (effect == EF_BLUELIGHTBODY || effect == EF_BUNSINJYUTSU2) {
          if (!subject.HasId(effect))
            subject.LaunchEffect(effect, 55);
        } else {
          subject.LaunchEffect(effect, vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
        }
      };
      show(player);
      if (CGameActor* actor = world.GetGameActorByAID(kResidents + 1))
        show(*actor);
      if (EditedAny({"DistanceFade", "FadeStart"})) {
        if (CGameActor* farActor = world.GetGameActorByAID(kResidents + 2))
          show(*farActor);
      }
      return 2200;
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
      if (!Edited("Sharpen")) {
        if (!step && !preview::UserInControl()) Place(game, 46, 46);
        Frame(45, 240, 16, 6.0f, 8.0f);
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
      // Dusk, whatever DayNightCycle is set to or being edited to: by day no window is lit. The game's effect options
      // turn the windows off as well.
      const auto sky = [&](int minute) {
        PanelControl(game, "DayNightCycle.dll", "TimeOfDay", 3);
        PanelControl(game, "DayNightCycle.dll", "FixedTime", minute);
      };
      if (!step) {
        SetOption(TT_EFFECT_ON_OFF, true);
        SetOption(TT_MIN_EFFECT_ON_OFF, false);
      }
      if (Edited("DuskDelay")) {
        // Dusk from 18:20 to 19:35 in five seconds, a moment of night, then again: the windows light one after another.
        const int moment = static_cast<int>(step % 65);
        sky(1100 + 75 * (moment < 50 ? moment : 50) / 50);
        return 100;
      }
      sky(1185);  // every eligible window is fully lit at any delay, and the street still shows
      if (EditedAny({"Flies", "FlySpeed", "FlySize"})) {
        // Close to the two lit windows of the near house, beside the player.
        Frame(80, 120, 10);
        if (!preview::UserInControl()) Place(game, 43, 44);
      } else if (Edited("Flicker")) {
        Frame(80, 100, 10);  // one window and its light on the ground
        if (!preview::UserInControl()) Place(game, 43, 44);
      } else {
        Frame(45, 150, 10, 5.0f, 14.0f);  // windows of a house on each side, with their light on the paving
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
        Frame(45, 140, 20, 0.0f, 0.0f, true);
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
        for (int i = 0; i < 25; ++i) GroundUnit(game, kAppleOfIdun, column + i % 5 - 2, row + i / 5 - 2, i);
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
      // The bay (scripts/preview_room.py): beach at the spawn, sea plants from cell 41, the boat near cell 48.
      if (Edited("Wakes") || !*g_setting) {
        Frame(45, *g_setting ? 150 : 340, 26);
        if (!preview::UserInControl()) Walk(game, player, step % 2 ? 41 : 44, step % 2 ? 44 : 41);
        return 1500;
      }
      // A live edit keeps the player where the last setting's scene left her: each scene has its own place. Placed, so
      // that both clients of a pair show her on the same cell, and again until the walk of the scene before has ended.
      int x = 40, y = 40;
      if (Edited("Floating")) {
        Frame(45, 100, 16);  // as close as the camera goes, the boat beside her
        x = 47, y = 50;
      } else if (Edited("SeaPlants")) {
        Frame(45, 100, 35);  // between the two seaweeds
        x = 45, y = 42;
      } else if (Edited("Refraction")) {
        // Waves do the bending, and the pool is calm: its strongest ripples, over the straight lines of the bed. She
        // stands still, as her wake would hide them. Repeated: restoring the settings resets the ripples.
        Frame(45, 110, 50);
        PanelControl(game, "EnhancedWater.dll", "Ripples", 200);
        if (step < 5 && !preview::UserInControl()) Place(game, 25, 25);
        return 700;
      } else if (Edited("Caustics")) {
        Frame(45, 100, 55);  // the coral on the bed shows the bending
        x = 42, y = 44;
      } else if (EditedAny({"Glints", "Ripples"})) {
        Frame(225, 110, 45);  // towards the sun, at its own height: its mirror image, broken by the ripples, lies in view
        x = y = 43;
      } else Frame(45, 300, 32);
      if (!preview::UserInControl()) Place(game, x, y);
      return step < 5 ? 250 : 0;
    }
    if (Is(plugin, "Critters")) {
      // The creatures are a few units across.
      if (Edited("Embers")) {
        // The flames with the dark air above them, where the embers rise: they are specks, so close.
        Frame(45, 150, 12, 0.0f, 24.0f);
      }
      else if (EditedAny({"Pollen", "PollenAmount"})) Frame(45, 110, 60);
      else if (Edited("Underwater")) Frame(45, 110, 16);
      else if (Edited("Splashes")) Frame(45, 100, 24);
      else if (Edited("CaveDrips")) Frame(45, 70, 24);
      else if (Edited("Dragonflies")) {
        // In the pool: they fly about her, over the water only.
        if (!step && !preview::UserInControl()) Place(game, 24, 24);
        Frame(45, 80, 24);
      }
      else Frame(45, 90, 30, 0.0f, 7.0f);  // she is whole in the manager's wide view too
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
  static bool g_restarted;

  bool InstallGraphicsDemo(const RoHostApi* host) {
    g_restarted = true;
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
    static unsigned next, step;
    if (g_restarted) {
      g_restarted = false;
      next = step = 0;
      g_frame.set = false;
    }
    if (g_mouse.x < 0) g_groundOverlaySkip = 1;  // the game leaves its cell cursor where the mouse last was
    if (g_frame.set && elapsedMs < kFrameMs) Frame(g_frame.rotation, g_frame.distance, g_frame.tilt, g_frame.side, g_frame.lift, g_frame.hud);
    if (!mode->scene || !mode->scene->player || next == UINT_MAX || elapsedMs < next) return;
    // Let the sparring and combat timelines place their target first.
    if (!step) {
      if (elapsedMs < 600) return;
      next = 600;
    }
    // From when the event was due, not from this frame: the two clients of a pair keep the same times. After a pause
    // (a hidden preview) the missed events are not made up for.
    if (elapsedMs - next > 2000) next = elapsedMs;
    const unsigned delay = Event(*mode, plugin, step);
    next = delay ? next + delay : UINT_MAX;
    ++step;
  }
}
