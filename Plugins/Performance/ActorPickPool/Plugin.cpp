// CGameActor::SetRenderInfo runs for every drawn actor each frame (CRenderObject::DrawSprite, CPc's layers): it builds
// the actor's click rectangle, an ActorPickInfo allocated with `new`, and hands it to CActorPickNode::AddPickInfo;
// CActorPickNode::Clear deletes them all at the start of the next frame (CGameMode::OnUpdate). Choosing the
// rectangle's depth asks CGameActor::GetEffectiveJob up to 6 times, and the info's job and kind up to twice more.
//
// - SetRenderInfo (hooked, virtual slot of CGameActor) is reimplemented step for step: same tests in the same order,
//   with GetEffectiveJob asked once (it has no side effect: CGameActor::GetStateFlags is a plain getter, ActorLookup
//   relies on the same), and the info taken from a pool this plugin owns instead of the exe's heap. The info still
//   goes through the exe's CActorPickNode::AddPickInfo, so every hook on it (ClickArea) sees it as before.
// - CActorPickNode::Clear (hooked) blanks the pool's entries in the tree before the original runs (it skips null
//   entries and deletes the rest: items' and skills' infos, still allocated by the exe), then recycles the pool.
//   Nothing keeps an ActorPickInfo past Clear (CGameMode's pick handlers use it within the frame), as with delete.
// - The minimum rectangle size is the original's function-local static: UiScaleX * 40 at the first call with
//   trackBounds set, which this detour sees first.
//
// - The pick tree's lists: CActorPickNode::Clear also deletes the tree's children each frame, so every info goes to
//   the root's std::list<ActorPickInfo*>, one node allocated per actor per frame and freed at the next Clear.
//   ClearDetour deletes what the original deletes (the exe's own infos) and moves the root's nodes to a spare list;
//   AddPickInfo (hooked) walks down the tree as the original and, with a spare node, splices it in holding the info:
//   the same pointer at the same place in the same list, without the heap. Same heap, same allocator type: a node
//   moves between the lists as std::list::splice allows.
//
// Load order: plugins without a dependency between them initialise by name, so this one hooks SetRenderInfo before
// ClickArea, whose detour therefore runs first and sets up its AddPickInfo rewrite as with the original. On
// AddPickInfo the chain is the other way round: ClickArea's detour runs first and this one adds what it was handed.
//
// Verify (setting): runs the original as well, takes the info it adds at AddPickInfo and compares it bit for bit
// with the one computed here (which is then not added); a summary goes to RoPluginHost.log once a second. Compare
// with ClickArea's Shift at 0: it rewrites the original's info after it was built.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Client/Mode/GameModeEnums.h"
#include "Client/Session/Session.h"
#include "Contents/Actors/ActorPickNode.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/RenderObject.h"
#include "Network/Packets/NoticeEnums.h"
#include "Render/Renderer.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <list>
#include <memory>
#include <vector>

namespace {
  constexpr const char* kName = "ActorPickPool";
  constexpr std::size_t kBlock = 1024;

  const RoHostApi* g_host;
  bool g_verify;
  std::uint32_t g_compared, g_mismatches, g_logged;
  DWORD g_lastReport;

  void (CGameActor::*g_setRenderInfo)(const float*, float, float);
  void (CActorPickNode::*g_clear)();
  void (CActorPickNode::*g_addPickInfo)(ActorPickInfo*);

  // ActorPickInfos handed out since the last CActorPickNode::Clear: blocks are kept, so a steady crowd allocates
  // nothing.
  struct Pool {
    std::vector<std::unique_ptr<ActorPickInfo[]>> blocks;
    std::size_t used = 0;

    ActorPickInfo* Acquire() {
      if (used == blocks.size() * kBlock) blocks.push_back(std::make_unique<ActorPickInfo[]>(kBlock));
      ActorPickInfo* info = &blocks[used / kBlock][used % kBlock];
      ++used;
      return info;
    }

    bool Owns(const ActorPickInfo* info) const {
      for (const auto& block : blocks) {
        if (info >= block.get() && info < block.get() + kBlock) return true;
      }
      return false;
    }
  } g_pool;

  // The original's s_minPickSize: set at the first call with trackBounds.
  bool g_haveMinimum;
  int g_minimum;

  // Verify: the info the original added (captured at AddPickInfo, not changed).
  bool g_capturing, g_captured;
  ActorPickInfo g_original;

  // The root list's nodes, kept from one Clear to the next AddPickInfos.
  std::list<ActorPickInfo*> g_spare;

  void Blank(CActorPickNode& node) {
    for (ActorPickInfo*& info : node.pickInfos) {
      if (info && g_pool.Owns(info)) info = nullptr;
    }
    for (CActorPickNode* child : node.children) {
      if (child) Blank(*child);
    }
  }

  void Report(const ActorPickInfo* original, const ActorPickInfo* ours, std::uint32_t aid) {
    ++g_compared;
    const bool same = original && ours ? std::memcmp(original, ours, sizeof(ActorPickInfo)) == 0 : original == ours;
    if (!same) {
      ++g_mismatches;
      if (g_logged < 20) {
        ++g_logged;
        if (original && ours) {
          g_host->Log("%s: verify: aid %u mismatch: original (%g,%g,%g)-(%g,%g,%g) job %d kind %d, new (%g,%g,%g)-(%g,%g,%g) job %d kind %d",
                      kName, aid, original->corners[0].x, original->corners[0].y, original->corners[0].z, original->corners[1].x,
                      original->corners[1].y, original->corners[1].z, original->job, original->kind, ours->corners[0].x, ours->corners[0].y,
                      ours->corners[0].z, ours->corners[1].x, ours->corners[1].y, ours->corners[1].z, ours->job, ours->kind);
        } else {
          g_host->Log("%s: verify: aid %u mismatch: original %s an info, new %s", kName, aid, original ? "added" : "did not add",
                      ours ? "did" : "did not");
        }
      }
    }
    const DWORD now = GetTickCount();
    if (now - g_lastReport >= 1000) {
      g_lastReport = now;
      g_host->Log("%s: verify: %u pick infos compared, %u mismatches", kName, g_compared, g_mismatches);
      g_compared = g_mismatches = 0;
    }
  }

  struct ActorHook : CGameActor {
    // The pick depth of CGameActor::SetRenderInfo, with the job asked once.
    float PickDepth(int job) {
      const bool inverted = (g_pickModifierKey == 0 && g_pickInvert != 0) || (g_pickModifierKey != 0 && g_pickInvert == 0);
      const bool pet = this->objectType == NPC_PET_TYPE;
      float depth = 0.0f;
      if (g_session.IsPlayerJob(job)) {
        if (g_session.GetSiegeMode() != 0) {
          const bool local = g_session.IsLocalPlayerAid(this->GetGdid()) != 0;
          depth = inverted ? (local ? 400.0f : 100.0f) : (local ? 100.0f : 400.0f);
        } else {
          depth = inverted ? 400.0f : 100.0f;
        }
      } else if (g_session.IsNpcJob(job) == true) {
        depth = inverted ? 100.0f : 200.0f;
      } else if (g_session.IsMonsterClass(job)) {
        depth = pet ? 50.0f : (inverted ? 200.0f : 400.0f);
      } else if (g_session.IsCompanionJob(job) != 0) {
        depth = 200.0f;
      }
      switch (this->objectType) {
      case NPC_MERSOL_TYPE:
      case NPC_ELEMENTAL_TYPE:
      case NPC_ABR_TYPE:
      case NPC_BIONIC_TYPE:
        depth = 50.0f;
        break;
      }
      return depth;
    }

    // Fills `info` as the original does; false when it adds none (bounds never grown: nothing was drawn).
    bool Fill(const float* bounds, ActorPickInfo& info) {
      if (bounds[0] == static_cast<float>(g_renderer->viewport.width) && bounds[1] == static_cast<float>(g_renderer->viewport.height) &&
          bounds[2] == 0.0f && bounds[3] == 0.0f) {
        return false;
      }
      const int job = this->GetEffectiveJob(-1);
      const float depth = PickDepth(job);
      info.corners[0].x = bounds[0] < bounds[2] ? bounds[0] : bounds[2];
      info.corners[0].y = bounds[1];
      info.corners[0].z = depth + bounds[4];
      info.corners[1].x = bounds[0] > bounds[2] ? bounds[0] : bounds[2];
      info.corners[1].y = bounds[3];
      info.corners[1].z = depth + bounds[4];
      info.accountId = this->render.accountId;
      info.job = job;
      info.pkMode = this->pkModeOrPetPerformance;
      if (this->objectType == NPC_PET_TYPE) {
        info.kind = ACTOR_PICK_PET;
      } else if (g_session.IsCompanionJob(job)) {
        info.kind = ACTOR_PICK_COMPANION;
      } else {
        info.kind = ACTOR_PICK_CHARACTER;
      }
      switch (this->objectType) {
      case NPC_MERSOL_TYPE:
      case NPC_ELEMENTAL_TYPE:
      case NPC_ABR_TYPE:
      case NPC_BIONIC_TYPE:
        info.kind = ACTOR_PICK_COMPANION;
        break;
      }
      const int width = static_cast<int>(info.corners[1].x - info.corners[0].x);
      if (width < g_minimum) {
        const float grow = static_cast<float>((g_minimum - width) / 2);
        info.corners[1].x += grow;
        info.corners[0].x -= grow;
      }
      const int height = static_cast<int>(info.corners[1].y - info.corners[0].y);
      if (height < g_minimum) {
        const float grow = static_cast<float>((g_minimum - height) / 2);
        info.corners[1].y += grow;
        info.corners[0].y -= grow;
      }
      return true;
    }

    void SetRenderInfoDetour(const float* bounds, float x, float y) {
      if (this->render.trackBounds != 0 && !g_haveMinimum) {
        g_haveMinimum = true;
        g_minimum = static_cast<int>(g_renderer->UiScaleX() * 40.0f);
      }
      if (!OptimizeSwitch_Enabled()) return (this->*g_setRenderInfo)(bounds, x, y);
      if (g_verify) {
        ActorPickInfo ours;
        const bool made = this->render.trackBounds != 0 && this->modelReady != true && Fill(bounds, ours);
        g_capturing = true;
        g_captured = false;
        (this->*g_setRenderInfo)(bounds, x, y);
        g_capturing = false;
        Report(g_captured ? &g_original : nullptr, made ? &ours : nullptr, this->render.accountId);
        return;
      }
      if (this->render.trackBounds != 0 && this->modelReady != true) {
        ActorPickInfo* info = g_pool.Acquire();
        if (!Fill(bounds, *info)) {
          --g_pool.used;
          return;  // the original returns before SetTlvert here
        }
        g_actorPickNode.AddPickInfo(info);
      }
      this->SetTlvert(x, y);
    }
  };

  struct PickNodeHook : CActorPickNode {
    void ClearDetour() {
      if (g_pool.used != 0) {
        if (this == &g_actorPickNode) Blank(*this);
        g_pool.used = 0;
      }
      if (this == &g_actorPickNode && OptimizeSwitch_Enabled()) {
        // What the original's loop does for this list, then its nodes are kept instead of erased.
        for (ActorPickInfo*& info : this->pickInfos) {
          if (info) {
            delete info;
            info = nullptr;
          }
        }
        g_spare.splice(g_spare.end(), this->pickInfos);
      }
      (this->*g_clear)();
    }

    void AddPickInfoDetour(ActorPickInfo* info) {
      if (g_capturing && !g_captured) {
        g_captured = true;
        g_original = *info;
      }
      if (g_spare.empty() || this != &g_actorPickNode || !OptimizeSwitch_Enabled()) return (this->*g_addPickInfo)(info);
      // CActorPickNode::AddPickInfo's walk down the tree.
      CActorPickNode* node = this;
      while (node->children[0] != nullptr) {
        const int x = static_cast<int>(info->corners[0].x);
        const int y = static_cast<int>(info->corners[0].y);
        const int centerX = node->bounds.right / 2;
        const int centerY = node->bounds.bottom / 2;
        if (x <= centerX) {
          node = node->children[y <= centerY ? 0 : 3];
        } else {
          node = node->children[(y > centerY) + 1];
        }
      }
      g_spare.front() = info;
      node->pickInfos.splice(node->pickInfos.end(), g_spare, g_spare.begin());
    }
  };
}

namespace {
  // The pool's infos taken out of the tree (CActorPickNode::Pick, which reads last frame's tree, skips no null).
  void RemovePooled(CActorPickNode& node) {
    node.pickInfos.remove_if([](const ActorPickInfo* info) { return info && g_pool.Owns(info); });
    for (CActorPickNode* child : node.children) {
      if (child) RemovePooled(*child);
    }
  }
}

// The tree must not keep infos in this DLL's pool: they leave it before the pool is freed. The spare list nodes go
// back to the heap they came from (same allocator, as the exe's own erase).
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  if (g_pool.used != 0) RemovePooled(g_actorPickNode);
  g_pool = Pool{};
  g_spare.clear();
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_host = host;
  g_pool = Pool{};
  g_spare.clear();
  g_compared = g_mismatches = g_logged = 0;
  g_lastReport = 0;
  g_haveMinimum = false;
  g_minimum = 0;
  g_capturing = g_captured = false;
  g_verify = host->SettingBool(kName, "Verify");
  if (!ro::HookVirtual<&CGameActor::SetRenderInfo>(host, &ActorHook::SetRenderInfoDetour, g_setRenderInfo, kName) ||
      !ro::Hook(host, &CActorPickNode::Clear, &PickNodeHook::ClearDetour, g_clear, kName) ||
      !ro::Hook(host, &CActorPickNode::AddPickInfo, &PickNodeHook::AddPickInfoDetour, g_addPickInfo, kName)) {
    return false;
  }
  if (g_verify) host->Log("%s: verifying against the original", kName);
  return true;
}
