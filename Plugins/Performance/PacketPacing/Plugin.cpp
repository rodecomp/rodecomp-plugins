// Spreads a burst of incoming game packets over several frames instead of handling them all in one.
//
// CGameMode::ProcessIncomingPackets reads and handles every packet waiting in the connection's input queue before the
// frame goes on. When a crowd appears at once (a hundred monsters spawned, each casting a skill), that is thousands
// of packets in one frame: spawns, skill casts with their effects, vanishes. That one frame then takes hundreds of
// milliseconds.
//
// While ProcessIncomingPackets runs (the game's own loop over CRagConnection::ReadPacket), the detour on ReadPacket stops
// handing out packets once the frame has spent kBudgetMs in that loop: it answers "nothing waiting", the game leaves
// its loop as it does when the queue is empty, and the rest stays in the connection's queue, in order, for the next
// frame. Nothing is dropped or reordered, and at least one packet is handled per frame. The game's ping and its own
// timeouts are unaffected: the queue is still filled from the socket every frame (CRagConnection::Update), and the
// leftover of a burst is handled within a few frames. A map change (ZC_NPCACK_MAPMOVE, ZC_NPCACK_SERVERMOVE) turns
// the budget off for the rest of that frame, so loading behaves as before. Replays read their own records and are
// left alone.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Replay/Replay.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/PacketId.h"

#include <cstdint>
#include <windows.h>

namespace {
  constexpr const char* kName = "PacketPacing";
  constexpr double kBudgetMs = 4.0;

  void (CGameMode::*g_processIncomingPackets)();
  bool (CRagConnection::*g_readPacket)(void*, unsigned short*);

  LARGE_INTEGER g_frequency;
  LONGLONG g_start;
  bool g_inLoop;
  bool g_unlimited;
  bool g_first;

  struct GameModeHook : CGameMode {
    void ProcessIncomingPacketsDetour() {
      if (!OptimizeSwitch_Enabled()) return (this->*g_processIncomingPackets)();
      LARGE_INTEGER now;
      QueryPerformanceCounter(&now);
      g_start = now.QuadPart;
      g_inLoop = g_replayAnimationScaling == 0;
      g_unlimited = false;
      g_first = true;
      (this->*g_processIncomingPackets)();
      g_inLoop = false;
    }
  };

  struct ConnectionHook : CRagConnection {
    bool ReadPacketDetour(void* output, unsigned short* bytes) {
      if (!g_inLoop || !OptimizeSwitch_Enabled()) return (this->*g_readPacket)(output, bytes);
      if (!g_unlimited && !g_first) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if ((now.QuadPart - g_start) * 1000.0 >= kBudgetMs * g_frequency.QuadPart) {
          return false;  // the rest waits in the queue for the next frame
        }
      }
      const bool read = (this->*g_readPacket)(output, bytes);
      if (read && g_inLoop) {
        g_first = false;
        const auto id = *static_cast<const std::uint16_t*>(output);
        if (id == ID_ZC_NPCACK_MAPMOVE || id == ID_ZC_NPCACK_SERVERMOVE) g_unlimited = true;
      }
      return read;
    }
  };
}

// The budget state only lives for one ProcessIncomingPackets call: only the hooks remain.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  g_inLoop = false;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_inLoop = g_unlimited = g_first = false;
  QueryPerformanceFrequency(&g_frequency);
  return ro::Hook(host, &CGameMode::ProcessIncomingPackets, &GameModeHook::ProcessIncomingPacketsDetour,
                  g_processIncomingPackets, kName) &&
         ro::Hook(host, static_cast<bool (CRagConnection::*)(void*, unsigned short*)>(&CRagConnection::ReadPacket),
                  &ConnectionHook::ReadPacketDetour, g_readPacket, kName);
}
