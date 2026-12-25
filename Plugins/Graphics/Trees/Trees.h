// Trees: the game side (Trees.cpp: the model nodes' draws, the leafy textures, the sway, each crown's look published
// per frame) and the render side (LeafEffect.cpp: a leafy draw redrawn with the crown's light and colours).
#ifndef RAGEXE_PLUGIN_TREES_TREES_H
#define RAGEXE_PLUGIN_TREES_TREES_H

#include "RenderLayerApi.h"
#include "TreesApi.h"

struct RoHostApi;

namespace trees {
  // The month (1-12) the crowns show instead of the calendar's, 0: the calendar's. Only the preview sets it.
  extern int g_previewMonth;
  constexpr const char* kName = "Trees";
  extern const RoHostApi* g_host;

  struct Settings {
    float swing;        // game pixels at a crown's top; 0: no sway
    bool volume, through, tints, treeSeasons, seasons, blossom;
    bool Looks() const { return volume || through || tints || seasons; }
  };
  extern Settings g_settings;

  // One leafy draw's look, as the shader reads it.
  struct LeafLook {
    float box[4];       // its box on the screen, game pixels: x0, y0, x1, y1
    float sun[2];       // the way to the sun on the screen (unit)
    float volume;       // 1: the crown lit as a round shape
    float through;      // the light through its sunward edge (0: none)
    float tint[3];      // the tree's own shade
    float autumn[3];    // the colour its leaves turn to
    float turn;         // PackTurn
    float rimeCaps;     // PackRimeAndCaps
  };

  // The frame's fog, shared by its leafy draws.
  struct LeafFrame {
    bool fog;
    float fogColor[3];
  };

  bool InstallTrees(const RoHostApi* host);
  // RoPlugin_Shutdown, after RenderLayer_RemoveAll: the leaves and crowns gathered are dropped.
  void UninstallTrees();
  // Trees_Crowns (TreesApi.h).
  unsigned CrownsNow(TreesCrown* out, unsigned most);

  // LeafEffect.cpp. False: the draw is left to the game.
  void PrepareLeafEffect();
  void DrawLeafEdges(const RenderLayerFrame& target, const LeafFrame& frame);
  bool DrawLeaves(const RenderLayerDraw& draw, const LeafFrame& frame, const LeafLook& look);
  void ReleaseLeafEffect(reshade::api::device* device);
}

#endif
