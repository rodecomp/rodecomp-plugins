#pragma once

// Optional in-process diagnostics, enabled by RENDERERDX12_GPUTIME=1. Names are
// process-lifetime GPU marker literals. CPU timestamps share the QPC clock.
struct DxFrameProfile {
  static constexpr unsigned capacity = 2048, maxMarks = 48;
  unsigned sequence, count;
  unsigned long long fence;
  long long published, drawn, submitted, signalled;
  float gpuMs;
  long long dequeued, workerStart, gpuStart, gpuEnd, callbackTicks[8];
  unsigned lists, resets, closes, executions, chunks;
  long long replayTicks, executeTicks;
  unsigned opaqueBytes, pathFlags;
  const char* opaqueReason;
  bool presented, opaqueHit, opaqueStored, shadowHit, shadowDrawn, replay;
  struct Pass { const char* name; float ms; } passes[maxMarks];
};
using ReadDxProfiles = unsigned (*)(DxFrameProfile*, unsigned, unsigned);
