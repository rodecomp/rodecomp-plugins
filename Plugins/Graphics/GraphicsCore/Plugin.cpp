// Own the shared world render, submission and map unload hooks. Effects register during their
// own initialization. Without contributions there is no colour pass or change to the scene.
// CSession::GetTalkType routes /graphics to the live controls registered by the effect DLLs.
// The first spell subscriber installs CRagEffect::RenderAniClip for all visible spell consumers.
// Restart-only: it is a base whose exports ThirdPerson and Critters look up and keep without depending on it.
#include "RoPlugin.h"
#include "Panel.h"
#include "PostEffect.h"
#include "Settings.h"
#include "WorldFrame.h"
#include "WorldSubmit.h"

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  using namespace enhanced;
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings", kName);
    return false;
  }
  g_host = host;
  return InstallWorldFrame(host) && InstallPostEffect() && InstallWorldSubmit(host) && InstallPanel(host);
}
