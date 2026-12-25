// CMsgEffect::SendMsg (AM_SETPOS) starts Miss at 5x. OnProcess resets the render scale to 1x,
// but returns early on a zero logical tick.
#include "RoPlugin.h"

#include "Client/Mode/GameModeEnums.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Effects/Core/MsgEffect.h"

namespace {
  constexpr const char* kName = "FixMissInitialScale";
  decltype(&CMsgEffect::SendMsg) g_sendMsg;

  struct MsgEffectHook : CMsgEffect {
    void SendMsgDetour(CGameObject* sender, std::int64_t message, std::int64_t b, std::int64_t c,
                       std::int64_t d, std::int64_t e, std::int64_t f, std::int64_t g) {
      (this->*g_sendMsg)(sender, message, b, c, d, e, f, g);
      if (message == AM_SETPOS && m_type == MET_MISS) {
        render.scale = 1.0f;
        m_scale = 1.0f;
      }
    }
  };
}

// Effects already spawned keep their corrected scale: only the hook (removed by the host) remains.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  return ro::HookVirtual<&CMsgEffect::SendMsg>(host, &MsgEffectHook::SendMsgDetour, g_sendMsg, kName);
}
