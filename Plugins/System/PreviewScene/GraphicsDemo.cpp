// In-scene events for Graphics previews. Every event goes through the client's own receivers or actor messages, so
// the provider under preview sees exactly what a server packet would produce. RO_PREVIEW_SETTING selects the event
// that displays the edited setting; without one each plugin cycles through its representative events.
#include "GraphicsDemo.h"
#include "Combat.h"
#include "ProviderApi.h"
#include "RoPlugin.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/GameModeEnums.h"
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
#include "Contents/Jobs/JobId.h"
#include "Contents/Items/ItemId.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/World/World.h"
#include "Network/Packets/NoticeEnums.h"
#include "UI/GameSettings/TalkType.h"

#include <climits>
#include <cstdint>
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

  // ZC_SPRITE_CHANGE2 LOOK_WEAPON: a dagger in the novice's hand for the weapon layer passes.
  void Weapon(CGameMode& game, int view) {
    unsigned char packet[15]{};
    const std::uint16_t id = 0x1d7;
    std::memcpy(packet, &id, 2);
    std::memcpy(packet + 2, &g_session.m_aid, 4);
    packet[6] = LOOK_WEAPON;
    std::memcpy(packet + 7, &view, 4);
    game.ReceiveSpriteChange2(packet);
  }

  // ZC_NOTIFY_MOVE from where the actor stands.
  void Walk(CGameMode& game, CGameActor& actor, int x, int y) {
    int column, row, subColumn, subRow;
    game.WorldSubcell(actor.placement.position.x, actor.placement.position.z, column, row, subColumn, subRow);
    const int route[] = {static_cast<int>(g_session.GetServerTime()), column, row, subColumn, subRow, x, y};
    actor.SendMsg(nullptr, AM_MOVE, reinterpret_cast<std::intptr_t>(route), 0, 0, 0, 0, 0);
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

  void SongUnit(CGameMode& game, int x, int y) {
#pragma pack(push, 1)
    struct {
      std::int16_t id = 0x11f, length = 0x13;
      std::uint32_t aid = kSongUnit, owner;
      std::int16_t x, y;
      unsigned char type = 158;  // Lullaby, the first Bard/Dancer song unit
      signed char level = 5;
      unsigned char visible = 1;
    } packet;
#pragma pack(pop)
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
    if (Is(plugin, "FixMissInitialScale")) {
      if (!target) return 500;
      if (step == 0) ServiceOptions::Set(TT_MISS_EFFECT_ON_OFF, true);
      // A zero-damage normal attack is the server's miss: the client shows Miss over the target.
      Hit(game, self, target->render.accountId, 0, 1, DMG_NORMAL);
      return 1400;
    }
    if (Is(plugin, "SkillAttackAnimation")) {
      if (!target) return 500;
      const bool vulcan = Edited("ArrowVulcan") || (!Edited("SonicBlow") && step % 2);
      SkillHit(game, vulcan ? CG_ARROWVULCAN : AS_SONICBLOW, target->render.accountId, vulcan ? 9000 : 16000, vulcan ? 9 : 8);
      return 3200;
    }
    if (Is(plugin, "HealthBars")) {
      if (step == 0 && !game.itemWindow) game.SendMsg(MM_TOGGLE_PLAYERGAGE, 0, 0, 0, 0);
      if (!target) return 500;
      target->hpGaugeFlags = EditedAny({"MiniBossWidth", "MiniBossHeight"}) ? 1 : EditedAny({"BossWidth", "BossHeight"}) ? 2 : 0;
      const int hp = 100 - static_cast<int>(step % 5) * 18;
      target->SendMsg(nullptr, AM_UPDATE_MONSTER_GAGE, hp, 100, 0, 0, 0, 0);
      return 1000;
    }
    if (Is(plugin, "MagicPowerGlow")) {
      Weapon(game, 1);  // the glow redraws the weapon layer
      player.SendMsg(nullptr, AM_STATUS_CHANGE, EFST_MAGICPOWER, 1, 0, 0, 0, 0);
      return 0;
    }
    if (Is(plugin, "WeaponTrails")) {
      Weapon(game, 1);
      // ElementalTint reads the player's own status list, which only the status receiver fills.
      if (Edited("ElementalTint")) Status(game, EFST_PROPERTYFIRE, true);
      return 0;
    }
    if (Is(plugin, "DynamicLights") || Is(plugin, "CombatImpact")) {
      if (!target) return 500;
      static constexpr int kSpells[] = {EF_FIREPILLARBOMB, EF_LIGHTBOLT, EF_ICECRASH, EF_HOLYHIT};
      target->LaunchEffect(kSpells[step % 4], vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
      return 2600;
    }
    if (Is(plugin, "DeathGrayscale")) {
      Village(game, step);
      player.SendMsg(nullptr, step % 2 ? AM_RESURRECTION : AM_DEAD, 0, 0, 0, 0, 0, 0);
      return step % 2 ? 2500 : 5000;
    }
    if (Is(plugin, "RealTimeShadows") || Is(plugin, "DayNightCycle")) {
      Village(game, step);
      return 2600;
    }
    if (Is(plugin, "PostProcessing")) {
      Village(game, step);
      // Bright light for the diffusion to spread, often enough to be on screen whenever the setting is moved.
      for (const std::uint32_t resident : {5u, 6u})
        if (CGameActor* actor = world.GetGameActorByAID(kResidents + resident))
          actor->LaunchEffect(EF_LIGHTBOLT, vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
      return 1300;
    }
    if (Is(plugin, "Foliage")) {
      // The panel's strongest wind, so the lean reads at a glance. Repeated: restoring the settings resets it.
      PanelControl(game, "Foliage.dll", "WindStrength", 200);
      return 1000;
    }
    if (Is(plugin, "DisableEffects")) {
      if (Edited("Scream")) game.ReceiveSkillUse(DC_SCREAM, 1, self, self, true);
      else if (Edited("Earthquake")) {
        ServiceOptions::Set(TT_QUAKE_ON_OFF, true);
        game.SendMsg(MM_QUAKE, CAMERA_SHAKE_DEFAULT, 0, 0, 0);
      } else if (Edited("Blindness")) {
        player.SendMsg(nullptr, AM_STATUS_CHANGE, EFST_HANDICAPSTATE_DEEPBLIND, step % 2 == 0, 0, 0, 0, 0);
      } else if (Edited("Hallucination")) {
        player.SendMsg(nullptr, AM_STATUS_CHANGE, EFST_ILLUSION, step % 2 == 0, 0, 0, 0, 0);
      } else if (Edited("RestoreSongs")) {
        int column, row;
        game.WorldCell(player.placement.position.x, player.placement.position.z, column, row);
        SongUnit(game, column + 2, row);
        return 0;
      } else game.ReceiveSkillUse(BA_FROSTJOKE, 1, self, self, true);
      return 4000;
    }
    if (Is(plugin, "Auras")) {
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
        if (!example || !example(&job, &level)) return 0;
        int column, row;
        game.WorldCell(player.placement.position.x, player.placement.position.z, column, row);
        game.SpawnStandingPc(kAuraGid, job, static_cast<short>(column + 2), static_cast<short>(row), 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, "Aura");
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
      // A Poring between the camera and the player covers the lower half of the hat effect when depth tested.
      int column, row;
      game.WorldCell(player.placement.position.x, player.placement.position.z, column, row);
      if (!preview::Spawn(game, 1002, column - 1, row - 1)) return 0;
      Hat(self, EF_MOONSTAR, true);
      return 0;
    }
    if (Is(plugin, "Critters") || Is(plugin, "EnhancedWater")) {
      if (Is(plugin, "Critters") ? !Edited("Splashes") : !EditedAny({"Wakes", "Ripples", "Foam"}) && *g_setting) return 0;
      // Pool bed cells 22..29 surround the dry centre 18..21 (scripts/preview_room.py).
      Walk(game, player, step % 2 ? 20 : 26, step % 2 ? 20 : 23);
      return 4500;
    }
    return 0;
  }
}

namespace preview {
  bool InstallGraphicsDemo(const RoHostApi*) {
    if (GetEnvironmentVariableA("RO_PREVIEW_SETTING", g_setting, sizeof(g_setting)) >= sizeof(g_setting)) g_setting[0] = 0;
    return true;
  }

  void GraphicsDemo(CGameMode* mode, const char* plugin, unsigned elapsedMs) {
    static unsigned last, next, step;
    if (elapsedMs < last) next = step = 0;  // the scene restarted
    last = elapsedMs;
    if (!mode->scene || !mode->scene->player || next == UINT_MAX || elapsedMs < next) return;
    // Let the sparring and combat timelines place their target first.
    if (!step && elapsedMs < 600) return;
    const unsigned delay = Event(*mode, plugin, step);
    next = delay ? elapsedMs + delay : UINT_MAX;
    ++step;
  }
}
