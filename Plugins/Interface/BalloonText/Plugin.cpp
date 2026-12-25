// Default look of the game's text balloons (NEMO ChangeUI*BalloonText*, ChangeNameBalloonFont*). Each setting is
// written after the constructor that sets the game's default, for the class it names and its subclasses:
// - UIBalloonText::UIBalloonText (every balloon): m_textColor (0xFFFFFF), m_outlineColor (0, the shadow),
//   m_fontHeight (12).
// - UITransBalloonText::UITransBalloonText (tooltip-style balloons with a frame, achievements, character info):
//   the same three plus m_borderColor (0x5C5C5C) and m_richText (0; 1 draws ^RRGGBB colour codes, NEMO's
//   "decoration").
// - CMode::ShowTooltip sets the mouse tooltip's colours and colour codes on every call, after the constructor: the
//   codes are passed as configured, and white text and the shadow are recoloured after it. Text the game colours itself
//   keeps its colour.
// - UINameBalloonText::SetName (names over characters) sets nameWidth and monsterType (the boss/MVP icon, 0 = none)
//   each time: the detour passes the configured icon when the game has none, and widens a narrower box after it.
// - UIVerticalNameBalloonText::UIVerticalNameBalloonText: nameWidth.
// - UICharInfoBalloonText (character select's info balloon) has an inlined constructor, and
//   UISelCharForUServerWnd::UpdateCharInfoBalloon sets its colours on every call: its values are applied after each.
//   Its Paint draws neither the frame nor colour codes, so the detour adds the frame and draws the text with its codes.
// - Name balloon font: g_nameBalloonFontHeight (13 on Korea/Indonesia, else 12) and g_serviceFlag06 (bold, same
//   service types) are set by InitializeServiceStrings; they are overwritten after it.
// A colour is "RRGGBB" text, kept as the 0xBBGGRR the game draws with; empty keeps the game's. A number 0 keeps the
// game's (or -1 for the icon type).
// Loaded into a running game, the name font changes at once and balloons as they are created; unloading puts the game's
// name font back. A balloon belongs to its mode or window, so none outlives the scene it was made for.
#include "RoPlugin.h"

#include "Client/Application/ApplicationWindow.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "UI/Login/UISelCharForUServerWnd.h"
#include "UI/Text/UIBalloonText.h"
#include "UI/Text/UICharInfoBalloonText.h"
#include "UI/Text/UINameBalloonText.h"
#include "UI/Text/UITransBalloonText.h"
#include "Client/Mode/CGameMode.h"
#include "../../System/GameControl/GameControlApi.h"

#include <cstdint>
#include <cstdio>
#include <iterator>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {
  constexpr const char* kName = "BalloonText";

  // One class's overrides; -1 keeps the game's value.
  struct Look {
    long long text = -1;
    long long shadow = -1;
    long long border = -1;
    int fontSize = 0;
    int richText = -1;
  };

  Look g_base;      // UIBalloonText
  Look g_trans;     // UITransBalloonText
  Look g_charInfo;  // UICharInfoBalloonText
  int g_nameWidth;
  int g_verticalNameWidth;
  int g_iconType = -1;
  int g_nameFontSize;
  int g_nameBold = -1;  // -1 game's, 0 normal, 1 bold
  bool g_fontHooked;
  int g_gameFontHeight;  // the game's own values
  bool g_gameBold;
  int g_startFontHeight;  // after InitializeServiceStrings and the overrides
  bool g_startBold;

  // "RRGGBB" (optional '#') as 0xBBGGRR, -1 for empty or invalid.
  long long ParseColor(const char* text) {
    if (text == nullptr) {
      return -1;
    }
    if (*text == '#') {
      ++text;
    }
    if (std::strlen(text) != 6) {
      return -1;
    }
    char* end = nullptr;
    const unsigned long value = std::strtoul(text, &end, 16);
    return *end == '\0' ? static_cast<long long>(RGB(value >> 16 & 0xFF, value >> 8 & 0xFF, value & 0xFF)) : -1;
  }

  void ApplyBase(UIBalloonText* balloon, const Look& look) {
    if (look.text >= 0) {
      balloon->m_textColor = static_cast<std::uint32_t>(look.text);
    }
    if (look.shadow >= 0) {
      balloon->m_outlineColor = static_cast<std::uint32_t>(look.shadow);
    }
    if (look.fontSize > 0) {
      balloon->m_fontHeight = look.fontSize;
    }
    if (look.richText >= 0) {
      balloon->m_richText = static_cast<unsigned char>(look.richText);
    }
  }

  void ApplyTrans(UITransBalloonText* balloon, const Look& look) {
    ApplyBase(balloon, look);
    if (look.border >= 0) {
      balloon->m_borderColor = static_cast<std::uint32_t>(look.border);
    }
  }

  bool Changes(const Look& look) {
    return look.text >= 0 || look.shadow >= 0 || look.border >= 0 || look.fontSize > 0 || look.richText >= 0;
  }

  UIBalloonText* (UIBalloonText::*g_balloonCtor)();
  UITransBalloonText* (UITransBalloonText::*g_transCtor)();
  void (UINameBalloonText::*g_setName)(const CActorNameCard&, bool, unsigned char);
  decltype(&CMode::ShowTooltip) g_showTooltip;
  UIVerticalNameBalloonText* (UIVerticalNameBalloonText::*g_verticalCtor)();
  void (UISelCharForUServerWnd::*g_updateCharInfo)(int, int, std::uint32_t);
  void (UICharInfoBalloonText::*g_paintCharInfo)();
  decltype(&InitializeServiceStrings) g_initializeServiceStrings;

  struct BalloonHook : UIBalloonText {
    UIBalloonText* CtorDetour() {
      UIBalloonText* self = (this->*g_balloonCtor)();
      ApplyBase(self, g_base);
      return self;
    }
  };

  struct TransHook : UITransBalloonText {
    UITransBalloonText* CtorDetour() {
      UITransBalloonText* self = (this->*g_transCtor)();
      ApplyTrans(self, g_trans);
      return self;
    }
  };

  struct TooltipHook : CMode {
    void ShowTooltipDetour(const char* value, int x, int y, std::uint32_t color, unsigned char richText, unsigned char convert) {
      if (g_trans.richText >= 0) {
        richText = static_cast<unsigned char>(g_trans.richText);
      }
      (this->*g_showTooltip)(value, x, y, color, richText, convert);
      if (this->tooltip == nullptr) {
        return;
      }
      const long long text = g_trans.text >= 0 ? g_trans.text : g_base.text;
      const long long shadow = g_trans.shadow >= 0 ? g_trans.shadow : g_base.shadow;
      if (text >= 0 && (color & 0xFFFFFF) == 0xFFFFFF) {
        this->tooltip->m_textColor = static_cast<std::uint32_t>(text);
      }
      if (shadow >= 0) {
        this->tooltip->m_outlineColor = static_cast<std::uint32_t>(shadow);
      }
    }
  };

  struct NameHook : UINameBalloonText {
    void SetNameDetour(const CActorNameCard& card, bool stripHash, unsigned char type) {
      if (type == MONSTER_BALLOON_NO_ICON && g_iconType > 0) {
        type = static_cast<unsigned char>(g_iconType);
      }
      (this->*g_setName)(card, stripHash, type);
      if (this->nameWidth < g_nameWidth) {
        const int added = g_nameWidth - this->nameWidth;
        this->nameWidth = g_nameWidth;
        this->Resize(this->geometry.width + added, this->geometry.height);
        this->Invalidate();
      }
    }
  };

  struct VerticalHook : UIVerticalNameBalloonText {
    UIVerticalNameBalloonText* CtorDetour() {
      UIVerticalNameBalloonText* self = (this->*g_verticalCtor)();
      if (g_verticalNameWidth > 0) {
        self->nameWidth = g_verticalNameWidth;
      }
      return self;
    }
  };

  struct SelCharHook : UISelCharForUServerWnd {
    void UpdateCharInfoBalloonDetour(int x, int y, std::uint32_t color) {
      (this->*g_updateCharInfo)(x, y, color);
      if (this->characterInfoBalloon != nullptr) {
        ApplyTrans(this->characterInfoBalloon, g_charInfo);
      }
    }
  };

  struct CharInfoHook : UICharInfoBalloonText {
    void PaintDetour() {
      if (this->m_richText == 0) {
        (this->*g_paintCharInfo)();
      } else {
        // The original's two columns, with DrawColoredText in place of DrawShadowedText.
        this->ClearSurface(0xFFFF00FF);
        int y = 6;
        for (std::size_t i = 0; i < this->m_lines.size(); ++i) {
          const char* line = this->m_lines[i].c_str();
          std::uint32_t color = this->m_textColor;
          this->DrawColoredText(i & 1 ? 50 : 6, y, line, 0, color, 0, this->m_fontHeight, true);
          if (i & 1) {
            y += this->TextHeight(line, 0, 0, this->m_fontHeight, 0, 0) + 4;
          }
        }
      }
      if (g_charInfo.border >= 0) {
        this->DrawRoundedOutline(0, 0, this->geometry.width, this->geometry.height, this->m_borderColor);
      }
    }
  };

  void ApplyNameFont() {
    g_gameFontHeight = g_nameBalloonFontHeight;
    g_gameBold = g_serviceFlag06;
    if (g_nameFontSize > 0) {
      g_nameBalloonFontHeight = g_nameFontSize;
    }
    if (g_nameBold >= 0) {
      g_serviceFlag06 = g_nameBold != 0;
    }
    g_startFontHeight = g_nameBalloonFontHeight;
    g_startBold = g_serviceFlag06;
  }

  void InitializeServiceStringsDetour(char* protection) {
    g_initializeServiceStrings(protection);
    ApplyNameFont();
  }

  // Both globals are read when a name is set (its size) and painted; the pointed-at name is re-set every hover.
  void RefreshName(CGameMode& game) {
    if (game.nameBalloon) game.nameBalloon->Invalidate();
  }

  using gamecontrol::ControlKind;
  const gamecontrol::PanelControl controls[] = {
    {L"Name font size", ControlKind::Range, nullptr, 8, 32, [](CGameMode&) { return g_nameBalloonFontHeight; },
     [](CGameMode& game, int v) { g_nameBalloonFontHeight = v; RefreshName(game); }},
    {L"Bold names", ControlKind::Toggle, nullptr, 0, 1, [](CGameMode&) { return int(g_serviceFlag06); },
     [](CGameMode& game, int v) { g_serviceFlag06 = v != 0; RefreshName(game); }},
    {L"Restore startup values", ControlKind::Action, nullptr, 0, 0, nullptr, [](CGameMode& game, int) {
       g_nameBalloonFontHeight = g_startFontHeight;
       g_serviceFlag06 = g_startBold;
       RefreshName(game);
     }},
  };
  const gamecontrol::ExtensionPanel panel = {L"Name font", L"Names over characters; applies when a name is next shown.", controls,
                                             unsigned(std::size(controls)), [](CGameMode&, wchar_t* text, unsigned size) {
                                               swprintf_s(text, size, L"%d px %ls   |   startup %d px %ls", g_nameBalloonFontHeight,
                                                          g_serviceFlag06 ? L"bold" : L"normal", g_startFontHeight,
                                                          g_startBold ? L"bold" : L"normal");
                                             }};

  Look ReadLook(const RoHostApi* host, const char* prefix, bool trans) {
    const std::string p = prefix;
    Look look;
    look.text = ParseColor(host->SettingString(kName, (p + "TextColor").c_str()));
    look.shadow = ParseColor(host->SettingString(kName, (p + "ShadowColor").c_str()));
    look.fontSize = static_cast<int>(host->SettingInt(kName, (p + "FontSize").c_str()));
    if (trans) {
      look.border = ParseColor(host->SettingString(kName, (p + "BorderColor").c_str()));
      const char* codes = host->SettingString(kName, (p + "ColorCodes").c_str());
      look.richText = std::strcmp(codes, "On") == 0 ? 1 : std::strcmp(codes, "Off") == 0 ? 0 : -1;
    }
    return look;
  }
}

RO_PLUGIN_EXPORT const wchar_t* GameControl_PageV1() { return L"Interface/Names & labels"; }

RO_PLUGIN_EXPORT const gamecontrol::ExtensionPanel* GameControl_GetPanelV1() { return g_fontHooked ? &panel : nullptr; }

RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  if (g_fontHooked) {
    g_nameBalloonFontHeight = g_gameFontHeight;
    g_serviceFlag06 = g_gameBold;
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_base = ReadLook(host, "", false);
  g_trans = ReadLook(host, "Tooltip", true);
  g_charInfo = ReadLook(host, "CharInfo", true);
  g_nameWidth = static_cast<int>(host->SettingInt(kName, "NameWidth"));
  g_verticalNameWidth = static_cast<int>(host->SettingInt(kName, "VerticalNameWidth"));
  const char* icon = host->SettingString(kName, "NameIcon");
  g_iconType = std::strcmp(icon, "None") == 0 ? 0 : std::strcmp(icon, "Boss") == 0 ? 1 : std::strcmp(icon, "Mvp") == 0 ? 2 : -1;
  g_nameFontSize = static_cast<int>(host->SettingInt(kName, "NameFontSize"));
  const char* bold = host->SettingString(kName, "NameFontWeight");
  g_nameBold = std::strcmp(bold, "Bold") == 0 ? 1 : std::strcmp(bold, "Normal") == 0 ? 0 : -1;

  const bool base = Changes(g_base);
  const bool trans = Changes(g_trans);
  const bool charInfo = Changes(g_charInfo);
  const bool name = g_nameWidth > 0 || g_iconType > 0;
  const bool tooltip = g_base.text >= 0 || g_base.shadow >= 0 || g_trans.text >= 0 || g_trans.shadow >= 0 || g_trans.richText >= 0;
  const bool vertical = g_verticalNameWidth > 0;
  const bool font = g_nameFontSize > 0 || g_nameBold >= 0;
  if (!base && !trans && !charInfo && !name && !vertical && !font) {
    host->Log("%s: every setting keeps the game's look, nothing to do", kName);
    return true;
  }
  const bool hooked =
         (!base || ro::HookNamed(host, "??0UIBalloonText@@QAE@XZ", &BalloonHook::CtorDetour, g_balloonCtor, kName)) &&
         (!trans || ro::HookNamed(host, "??0UITransBalloonText@@QAE@XZ", &TransHook::CtorDetour, g_transCtor, kName)) &&
         (!tooltip || ro::Hook(host, &CMode::ShowTooltip, &TooltipHook::ShowTooltipDetour, g_showTooltip, kName)) &&
         (!name || ro::HookVirtual<&UINameBalloonText::SetName>(host, &NameHook::SetNameDetour, g_setName, kName)) &&
         (!vertical ||
          ro::HookNamed(host, "??0UIVerticalNameBalloonText@@QAE@XZ", &VerticalHook::CtorDetour, g_verticalCtor, kName)) &&
         (!charInfo ||
          (ro::Hook(host, &UISelCharForUServerWnd::UpdateCharInfoBalloon, &SelCharHook::UpdateCharInfoBalloonDetour, g_updateCharInfo,
                    kName) &&
           ro::HookVirtual<&UICharInfoBalloonText::Paint>(host, &CharInfoHook::PaintDetour, g_paintCharInfo, kName))) &&
         (!font ||
          (g_fontHooked = ro::Hook(host, &InitializeServiceStrings, &InitializeServiceStringsDetour, g_initializeServiceStrings, kName)));
  if (hooked && g_fontHooked && hWnd) {  // the game is running: its service strings are set
    ApplyNameFont();
  }
  return hooked;
}
