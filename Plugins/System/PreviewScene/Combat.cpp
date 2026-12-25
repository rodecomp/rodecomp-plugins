#include "Combat.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/CombatTypes.h"
#include "Contents/World/World.h"
#include "Network/Packets/NoticeEnums.h"
#include "Resource/World/TerrainResource.h"

#include <climits>

namespace preview {
  // Monster GIDs occupy the AID field of actor entries and actions. The separate character ID is for PCs.
  constexpr unsigned kMonsterGid = 0x7f000001;

  bool Spawn(CGameMode& game, unsigned job, int x, int y) {
    CWorld* world = game.scene;
    if (!world || !world->player || !world->terrain || g_session.m_aid == kMonsterGid ||
        x < 0 || x > 1023 || y < 0 || y > 1023 || !world->terrain->Walkable(x, y) ||
        job > SHRT_MAX || !g_session.IsMonsterClass(static_cast<int>(job))) {
      return false;
    }
    const char* sprite = g_session.GetJobName(job, -1);
    if (!sprite || !*sprite) {
      return false;
    }

    if (CGameActor* actor = world->GetGameActorByAID(kMonsterGid)) {
      if (actor->objectType != NPC_MOB_TYPE) {
        return false;
      }
      // A repeated stand entry moves the actor but never changes its sprite or actor class.
      // Out-of-sight releases the ID immediately and lets the world retire the old actor.
      if (actor->job != static_cast<int>(job)) {
        actor->SendMsg(nullptr, AM_OUTOFSIGHT, 0, 0, 0, 0, 0, 0);
      }
    }

    // Replay position: 10 bits each for x and y, then four for the facing direction.
    const unsigned char posDir[] = {
      static_cast<unsigned char>(x >> 2),
      static_cast<unsigned char>(((x & 3) << 6) | (y >> 4)),
      static_cast<unsigned char>(((y & 15) << 4) | 3),
    };
    game.SpawnStateActor(NPC_MOB_TYPE, kMonsterGid, 0, 200, 0, 0, 0, static_cast<short>(job),
                         0, 0, 0, 0, 0, 0, 0, 0, 0,  // appearance
                         0, 0, 0, 0, 0, 0, posDir, 1, 1, PCSTATE_STAND,
                         1, 0, -1, -1, 0, "Target", 0);
    return world->GetGameActorByAID(kMonsterGid) != nullptr;
  }

  bool Attack(CGameMode& game, unsigned damage, bool critical) {
    CWorld* world = game.scene;
    if (!world || !world->player || g_session.m_aid == kMonsterGid || !damage || damage > INT_MAX) {
      return false;
    }
    CGameActor* target = world->GetGameActorByAID(kMonsterGid);
    if (!target || target->objectType != NPC_MOB_TYPE) {
      return false;
    }

    // The notify-act handler faces the player, starts the swing and queues the hit and digits at impact.
    game.ReceiveActorAction(g_session.m_aid, kMonsterGid, g_session.GetServerTime(), 480, 288,
                            static_cast<int>(damage), 1, critical ? DMG_CRITICAL : DMG_NORMAL, 0, 0);
    return true;
  }
}
