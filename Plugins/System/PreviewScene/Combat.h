#pragma once

class CGameMode;

namespace preview {
  bool Spawn(CGameMode& game, unsigned job, int x, int y);
  bool Attack(CGameMode& game, unsigned damage, bool critical);
}
