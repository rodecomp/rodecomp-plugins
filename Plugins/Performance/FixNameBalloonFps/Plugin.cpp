// FixNameBalloonFps: the name shown over the character under the cursor (CGameMode::nameBalloon) is rebuilt on every
// frame: CGameMode::ShowActorNameBalloon -> UpdateNameBalloon calls UINameBalloonText::SetName and SetIcon each frame,
// and both call UIWindow::Resize, which deletes the window's GDI surface and creates a new one (CreateBitmapDC), then
// invalidates it, so UINameBalloonText::Paint redraws every line with GDI text each frame.
// - UIWindow::Resize, only while SetName or SetIcon of a UINameBalloonText runs: at the size the window already has, the
//   surface is kept and only invalidated. A new surface would be filled with 0xFFFF00FF, and Paint starts with
//   ClearSurface(0xFFFF00FF) over the whole surface, so the pixels are the same.
// - UINameBalloonText::Paint: skipped while everything it draws from is what it drew last time on that surface (lines,
//   colours, icon, frame, monster type, size, font height). The surface still holds that picture. An animated .gif
//   icon is always repainted.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Contents/Configuration/ServiceConfiguration.h"
#include "Render/DeviceContext/DCBitmap.h"
#include "UI/Text/UIBalloonText.h"
#include "UI/Text/UINameBalloonText.h"
#include "UI/Window/UIWindow.h"

#include <string>
#include <vector>

namespace {
  constexpr const char* kName = "FixNameBalloonFps";

  void (UIWindow::*g_resize)(int, int);
  void (UINameBalloonText::*g_setName)(const CActorNameCard&, bool, unsigned char);
  void (UINameBalloonText::*g_setIcon)(const char*, unsigned char);
  void (UINameBalloonText::*g_paint)();

  UIWindow* g_building;  // the balloon whose SetName/SetIcon is running

  struct Painted {
    std::uint32_t generation = 0;
    const UIWindow* window = nullptr;
    const void* surface = nullptr;
    std::vector<std::string> lines;
    std::string icon;
    std::uint32_t text = 0, outline = 0;
    int width = 0, height = 0, fontHeight = 0;
    unsigned char monsterType = 0, framed = 0;
    bool flag06 = false;
  } g_painted;

  struct WindowHook : UIWindow {
    void ResizeDetour(int width, int height) {
      if (g_building == this && OptimizeSwitch_Enabled() && this->geometry.surface &&
          this->geometry.width == width && this->geometry.height == height) {
        this->Invalidate();
        return;
      }
      (this->*g_resize)(width, height);
    }
  };

  struct BalloonHook : UINameBalloonText {
    void SetNameDetour(const CActorNameCard& card, bool stripHash, unsigned char monsterType) {
      if (!OptimizeSwitch_Enabled()) return (this->*g_setName)(card, stripHash, monsterType);
      UIWindow* const outer = g_building;
      g_building = this;
      (this->*g_setName)(card, stripHash, monsterType);
      g_building = outer;
    }

    void SetIconDetour(const char* name, unsigned char framed) {
      if (!OptimizeSwitch_Enabled()) return (this->*g_setIcon)(name, framed);
      UIWindow* const outer = g_building;
      g_building = this;
      (this->*g_setIcon)(name, framed);
      g_building = outer;
    }

    bool SameAsPainted() const {
      const Painted& p = g_painted;
      return p.window == this && p.surface == this->geometry.surface && p.width == this->geometry.width &&
             p.height == this->geometry.height && p.text == this->m_textColor && p.outline == this->m_outlineColor &&
             p.monsterType == this->monsterType && p.framed == this->framed && p.fontHeight == g_nameBalloonFontHeight &&
             p.flag06 == g_serviceFlag06 && p.icon == this->iconName && p.lines == this->m_lines;
    }

    void PaintDetour() {
      if (!OptimizeSwitch_Enabled()) return (this->*g_paint)();
      const auto generation = OptimizeSwitch_Generation();
      const bool animated = this->iconName.find(".gif") != std::string::npos;
      if (!animated && g_painted.generation == generation && SameAsPainted()) return;
      (this->*g_paint)();
      Painted& p = g_painted;
      p.generation = generation;
      p.window = this;
      p.surface = this->geometry.surface;
      p.lines = this->m_lines;
      p.icon = this->iconName;
      p.text = this->m_textColor;
      p.outline = this->m_outlineColor;
      p.width = this->geometry.width;
      p.height = this->geometry.height;
      p.fontHeight = g_nameBalloonFontHeight;
      p.monsterType = this->monsterType;
      p.framed = this->framed;
      p.flag06 = g_serviceFlag06;
    }
  };
}

// Only the hooks remain: a kept surface is the size the game would have made. The last paint is forgotten.
RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  g_painted = Painted{};
  g_building = nullptr;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_painted = Painted{};
  g_building = nullptr;
  return ro::HookVirtual<&UIWindow::Resize>(host, &WindowHook::ResizeDetour, g_resize, kName) &&
         ro::HookVirtual<&UINameBalloonText::SetName>(host, &BalloonHook::SetNameDetour, g_setName, kName) &&
         ro::HookVirtual<&UINameBalloonText::SetIcon>(host, &BalloonHook::SetIconDetour, g_setIcon, kName) &&
         ro::HookVirtual<&UINameBalloonText::Paint>(host, &BalloonHook::PaintDetour, g_paint, kName);
}
