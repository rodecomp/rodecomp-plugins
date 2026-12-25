#pragma once
#include <jsoncons/json.hpp>
#include <set>
#include <string_view>
class CTexture;

class CGameMode;
struct RenderCommand;
struct RoHostApi;

// Scene Inspector: a hierarchy/inspector window for the map's 3D models with gizmos drawn over the world.
namespace modeldebug {
  bool Install(const RoHostApi* host);
  // Destroys the inspector window, its class and fonts.
  void Uninstall();
  // Game thread, once per frame after the world is drawn: picking, gizmos and the window's snapshot.
  void Frame(CGameMode& game);
  // Draws an overlay above the world: over the interface in the game, under the embedded inspector in a preview.
  void Draw(RenderCommand* command);
  bool Shown();
  void Show(bool shown);
  int Boxes();  // 0 off, 1 selected, 2 nearby, 3 all
  void SetBoxes(int boxes);
  extern const wchar_t* const kBoxNames[4];
  bool Labels();
  void SetLabels(bool labels);
  bool Vertices();
  void SetVertices(bool vertices);
  bool Faces();
  void SetFaces(bool faces);
  void CollectTextures(CGameMode& game, std::set<const CTexture*>& textures);
  jsoncons::ojson Query(CGameMode& game, std::string_view id, const jsoncons::ojson& args);
}
