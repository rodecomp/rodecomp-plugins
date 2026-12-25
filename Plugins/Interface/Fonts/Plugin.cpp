// Font and codepage overrides (WARP CustomFont group).
// Fonts: the game creates every system font in FontEntry::CreateSystemFont, its only CreateFontA call (embedded and
// private fonts go through CreateFontIndirectA and stay as they are, like WARP, which patched the CreateFontA calls).
// CreateSystemFont is hooked to mark the call, and gdi32!CreateFontA rewrites height, weight, charset and face only
// while the mark is set, so no other CreateFontA caller in the process is touched.
// Codepage: InitializeLanguage sets g_textCodePage per service type (overridden after it), LanguageCodePage maps a
// language to a codepage when g_inlineCharset is set (replaced), and UIChangeNameWnd::IsNameWithinLimit forces
// _setmbcp(949) before counting double-byte characters (replaced with the same count under the chosen codepage;
// _setmbcp(65001) is not a valid multibyte codepage, so 65001 leaves the 949 call as it is, as WARP does).
// TextLanguage: InitializeLanguage runs with g_serviceType set to the chosen language's service type and put back
//   after, so its switch picks that branch's g_language, g_textCodePage and g_serverLanguage (the language object that
//   splits and wraps text) as WARP TextEncoding's forced switch index does. CodePage, if set, still wins for the codepage.
//   Russia has no language of its own there: TextContext::SetFont takes its Cyrillic font by g_serviceType, so for
//   Cyrillic the detour sets the type for that call too.
// Italic: every system font is created italic (the same CreateFontA detour; NEMO SetDrawingFontItalic). NEMO's
// SetDrawingFontType is Charset, ResizeFontSizeMinL is HeightMode Limits, Enable/DisableOfficialCustomFonts are
// TrueTypeFonts, and UseAsciiOnAllLangTypes targets a langtype check this client no longer has.
// Custom fonts (font families 20-28: RixSquirrel, RixLoveangel, ...; WARP EnableCustomFonts / FixFontsCharset):
// - TrueTypeFonts: the .eot embedding (LoadEmbedFont through T2Embed, Korean service type only) is skipped, and it no
//   longer exits the client when an .eot file is missing. Instead, after CSession::InitClientData (where the .eot files
//   would load), every System\Font\*.ttf is added as a private font with AddFontResourceExA. The client creates those
//   fonts with face names such as "RixSquirrel_10.eot" (CreateFontIndirectA from FontCache::Get and
//   CreateEmbeddedFont); a gdi32!CreateFontIndirectA detour strips the ".eot" so the face matches the TrueType family.
// - Charset also applies where text is drawn: TextContext::SetFont gives the system families (below 20) charsets[family],
//   HANGUL for family 0 on Korea, and DrawText/MeasurePart convert the bytes with CodePage(m_charset), 949 for HANGUL,
//   whatever g_textCodePage is (Latin-1 accents then pair up into Korean characters). The detour sets m_charset to
//   Charset for those families, so text is converted with the codepage of the fonts it is drawn with.
// - CustomFontsCharset: TextContext::SetFont gives families 20 and up charsets[family], a zero (ANSI) entry, on every
//   service type but Korea; the detour sets the service type's own charset instead, as WARP's table does.
//   TrueTypeFonts needs it and turns it on. Charset (system fonts) and CustomFontsCharset (custom fonts) apply to
//   disjoint font families and never override each other.
// Loaded into a running game, the game's fonts are set aside and created again with the settings as text is drawn, and the
// language is set again; texts the game converted when it loaded its tables stay. Unloading puts the fonts and language back.
#include "RoPlugin.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Input/InputCharset.h"
#include "Client/Session/Session.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Configuration/ServiceEnums.h"
#include "Network/TextEncoding.h"
#include "Render/Text/EmbedFont.h"
#include "Render/Text/FontCache.h"
#include "Render/Text/TextContext.h"
#include "UI/Login/UIChangeNameWnd.h"
#include "UI/Window/UIWindowMgr.h"
#include "Utility/Text/LanguageCharset.h"
#include "Utility/Text/TextTokens.h"
#include "../../System/PreviewScene/ProviderApi.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mbctype.h>
#include <mbstring.h>
#include <string>
#include <vector>
#include <windows.h>

void InitializeLanguage();

namespace {
  constexpr const char* kName = "Fonts";

  enum class HeightMode { Unchanged, Character, Cell, Offset, Limits };
  enum class WeightMode { Unchanged, All, Offset, Separate };

  struct Charset {
    const char* name;
    int value;
  };
  constexpr Charset kCharsets[] = {
    {"ANSI", ANSI_CHARSET},       {"BALTIC", BALTIC_CHARSET},     {"CHINESEBIG5", CHINESEBIG5_CHARSET},
    {"DEFAULT", DEFAULT_CHARSET}, {"EASTEUROPE", EASTEUROPE_CHARSET}, {"GB2312", GB2312_CHARSET},
    {"GREEK", GREEK_CHARSET},     {"HANGUL", HANGUL_CHARSET},     {"MAC", MAC_CHARSET},
    {"OEM", OEM_CHARSET},         {"RUSSIAN", RUSSIAN_CHARSET},   {"SHIFTJIS", SHIFTJIS_CHARSET},
    {"SYMBOL", SYMBOL_CHARSET},   {"TURKISH", TURKISH_CHARSET},   {"VIETNAMESE", VIETNAMESE_CHARSET},
    {"JOHAB", JOHAB_CHARSET},     {"ARABIC", ARABIC_CHARSET},     {"HEBREW", HEBREW_CHARSET},
    {"THAI", THAI_CHARSET},
  };

  constexpr int kFirstCustomFamily = 20;
  constexpr char kEot[] = ".eot";

  // Custom font charset per service type (g_serviceType 0..20), WARP FixFontsCharset's table.
  constexpr BYTE kServiceCharsets[] = {
    HANGUL_CHARSET, ANSI_CHARSET,    SHIFTJIS_CHARSET,   GB2312_CHARSET, CHINESEBIG5_CHARSET, THAI_CHARSET,
    ANSI_CHARSET,   ANSI_CHARSET,    ANSI_CHARSET,       ANSI_CHARSET,   ANSI_CHARSET,        ANSI_CHARSET,
    ANSI_CHARSET,   ANSI_CHARSET,    RUSSIAN_CHARSET,    VIETNAMESE_CHARSET, ANSI_CHARSET,    ANSI_CHARSET,
    ANSI_CHARSET,   ARABIC_CHARSET,  ANSI_CHARSET};

  const RoHostApi* g_host;
  const char* g_face;  // null: unchanged
  HeightMode g_heightMode;
  int g_height, g_heightOffset, g_heightMin, g_heightMax;
  WeightMode g_weightMode;
  int g_weight, g_weightOffset, g_normalWeight, g_boldWeight;
  int g_charset = -1;  // -1: unchanged
  bool g_customFontsCharset;

  struct EmbeddedFont {
    HANDLE* reference;
    const char* name;
    int option;
  };
  std::vector<EmbeddedFont> g_skippedFonts;  // embedded fonts the game asked for
  std::vector<std::string> g_addedFonts;
  std::vector<FontEntry> g_gameFonts;  // the fonts the game had created before a live load
  // The language before this plugin changed it, put back on unload.
  bool g_languageChanged;
  decltype(::g_language) g_savedLanguage;
  decltype(::g_textCodePage) g_savedCodePage;
  decltype(::g_serverLanguage) g_savedServerLanguage;
  unsigned char g_savedInlineCharset;  // InitializeLanguage sets it for some languages only
  int g_codePage = -1; // -1: unchanged
  int g_textServiceType = -1; // -1: unchanged

  thread_local bool g_inSystemFont;

  void (FontEntry::*g_originalCreateSystemFont)();
  decltype(&::CreateFontA) g_originalCreateFontA;
  bool g_italic;
  decltype(&InitializeLanguage) g_originalInitializeLanguage;
  decltype(&LanguageCodePage) g_originalLanguageCodePage;
  int (UIChangeNameWnd::*g_originalIsNameWithinLimit)(std::string, int);
  void (TextContext::*g_originalSetFont)(int, int, unsigned char, unsigned char);
  void (CSession::*g_originalInitClientData)();
  decltype(&LoadEmbedFont) g_originalLoadEmbedFont;
  decltype(&::CreateFontIndirectA) g_originalCreateFontIndirectA;

  int AdjustHeight(int height) {
    switch (g_heightMode) {
    case HeightMode::Character:
      return -g_height;
    case HeightMode::Cell:
      return g_height;
    case HeightMode::Offset:
      return height + g_heightOffset;
    case HeightMode::Limits:
      // Like WARP: character heights (negative) are left alone, cell heights are clamped.
      if (height >= 0) {
        if (g_heightMin != 0 && height < g_heightMin) {
          height = g_heightMin;
        }
        if (g_heightMax != 0 && height > g_heightMax) {
          height = g_heightMax;
        }
      }
      return height;
    default:
      return height;
    }
  }

  int AdjustWeight(int weight) {
    switch (g_weightMode) {
    case WeightMode::All:
      return g_weight;
    case WeightMode::Offset:
      weight += g_weightOffset;
      return weight < 0 ? 0 : weight > 1000 ? 1000 : weight;
    case WeightMode::Separate:
      return weight == FW_NORMAL ? g_normalWeight : weight == FW_BOLD ? g_boldWeight : weight;
    default:
      return weight;
    }
  }

  HFONT WINAPI CreateFontHook(int height, int width, int escapement, int orientation, int weight, DWORD italic,
                              DWORD underline, DWORD strikeOut, DWORD charset, DWORD outPrecision, DWORD clipPrecision,
                              DWORD quality, DWORD pitchAndFamily, LPCSTR face) {
    if (g_inSystemFont) {
      height = AdjustHeight(height);
      weight = AdjustWeight(weight);
      if (g_charset >= 0) {
        charset = static_cast<DWORD>(g_charset);
      }
      if (g_face) {
        face = g_face;
      }
      if (g_italic) {
        italic = TRUE;
      }
    }
    return g_originalCreateFontA(height, width, escapement, orientation, weight, italic, underline, strikeOut, charset,
                                 outPrecision, clipPrecision, quality, pitchAndFamily, face);
  }

  struct FontEntryHook : FontEntry {
    void CreateSystemFont() {
      g_inSystemFont = true;
      (this->*g_originalCreateSystemFont)();
      g_inSystemFont = false;
    }
  };

  // From the language the game has set.
  void ChangeLanguage() {
    g_languageChanged = true;
    g_savedLanguage = g_language;
    g_savedCodePage = g_textCodePage;
    g_savedServerLanguage = g_serverLanguage;
    g_savedInlineCharset = g_inlineCharset;
    if (g_textServiceType >= 0) {
      const int serviceType = g_serviceType;
      g_serviceType = g_textServiceType;
      g_originalInitializeLanguage();
      g_serviceType = serviceType;
    }
    if (g_codePage >= 0) {
      g_textCodePage = static_cast<UINT>(g_codePage);
    }
  }

  void InitializeLanguageHook() {
    g_originalInitializeLanguage();
    ChangeLanguage();
  }

  unsigned LanguageCodePageHook(std::uint16_t) {
    return static_cast<unsigned>(g_codePage);
  }

  struct ChangeNameHook : UIChangeNameWnd {
    // UIChangeNameWnd::IsNameWithinLimit with _setmbcp(<codepage>) in place of _setmbcp(949).
    int IsNameWithinLimit(std::string name, int limit) {
      _setmbcp(g_codePage);
      int width = 0;
      for (std::size_t index = 0; index < name.size(); ++index) {
        switch (_mbsbtype(reinterpret_cast<const unsigned char*>(name.c_str()), index)) {
        case _MBC_SINGLE:
          ++width;
          break;
        case _MBC_TRAIL:
          width += 2;
          break;
        }
      }
      return width < limit ? 1 : 0;
    }
  };

  struct TextContextHook : TextContext {
    void SetFont(int family, int height, unsigned char bold, unsigned char italic) {
      if (g_textServiceType == ServiceRussia) {
        const int serviceType = g_serviceType;
        g_serviceType = ServiceRussia;
        (this->*g_originalSetFont)(family, height, bold, italic);
        g_serviceType = serviceType;
      } else {
        (this->*g_originalSetFont)(family, height, bold, italic);
      }
      if (family < kFirstCustomFamily) {
        if (g_charset >= 0) {
          this->m_charset = static_cast<unsigned>(g_charset);
        }
      } else if (g_customFontsCharset && g_serviceType >= 0 && g_serviceType < static_cast<int>(sizeof(kServiceCharsets))) {
        this->m_charset = kServiceCharsets[g_serviceType];
      }
    }
  };

  void AddTrueTypeFonts() {
    WIN32_FIND_DATAA found;
    HANDLE search = FindFirstFileA("System\\Font\\*.ttf", &found);
    if (search == INVALID_HANDLE_VALUE) {
      g_host->Log("%s: no System\\Font\\*.ttf to load", kName);
      return;
    }
    do {
      const std::string path = std::string("System\\Font\\") + found.cFileName;
      const int added = AddFontResourceExA(path.c_str(), FR_PRIVATE, nullptr);
      g_host->Log("%s: %s: %d font(s)", kName, path.c_str(), added);
      if (added > 0) {
        g_addedFonts.push_back(path);
      }
    } while (FindNextFileA(search, &found));
    FindClose(search);
  }

  struct SessionHook : CSession {
    void InitClientData() {
      (this->*g_originalInitClientData)();
      AddTrueTypeFonts();
    }
  };

  int LoadEmbedFontHook(HANDLE* reference, const char* name, int option) {
    g_skippedFonts.push_back({reference, name, option});
    return 0;
  }

  // Every window paints its text again. TextWidthCache remembers font handles and text sizes; it may not be loaded.
  void RepaintText() {
    g_windowMgr.InvalidateAll();
    if (const HMODULE cache = GetModuleHandleW(L"TextWidthCache.dll")) {
      if (const auto forget = reinterpret_cast<void (*)()>(GetProcAddress(cache, "TextWidthCache_ForgetV1"))) {
        forget();
      }
    }
  }

  HFONT WINAPI CreateFontIndirectHook(const LOGFONTA* font) {
    const std::size_t length = font ? std::strlen(font->lfFaceName) : 0;
    if (length > sizeof(kEot) - 1 && _stricmp(font->lfFaceName + length - (sizeof(kEot) - 1), kEot) == 0) {
      LOGFONTA stripped = *font;
      stripped.lfFaceName[length - (sizeof(kEot) - 1)] = '\0';
      return g_originalCreateFontIndirectA(&stripped);
    }
    return g_originalCreateFontIndirectA(font);
  }

  // The manager's preview of a mode whose own values still change nothing (their defaults): sample values show what the
  // mode is for. Never outside a preview.
  void SampleValues() {
    char edited[40];
    const DWORD size = GetEnvironmentVariableA("RO_PREVIEW_SETTING", edited, sizeof(edited));
    if (!preview::Interactive() || !size || size >= sizeof(edited)) {
      return;
    }
    if (std::strcmp(edited, "HeightMode") == 0) {
      if (g_heightMode == HeightMode::Offset && g_heightOffset == 0) {
        g_heightOffset = 4;
      } else if (g_heightMode == HeightMode::Limits && g_heightMin == 10 && g_heightMax == 0) {
        g_heightMax = 13;
      }
    } else if (std::strcmp(edited, "WeightMode") == 0) {
      if (g_weightMode == WeightMode::Offset && g_weightOffset == 0) {
        g_weightOffset = 300;
      } else if (g_weightMode == WeightMode::Separate && g_normalWeight == FW_NORMAL && g_boldWeight == FW_BOLD) {
        g_boldWeight = 550;
      }
    }
  }

  template <class Mode, std::size_t N>
  Mode ParseMode(const char* text, const char* const (&names)[N]) {
    for (std::size_t index = 0; index < N; ++index) {
      if (std::strcmp(text, names[index]) == 0) {
        return static_cast<Mode>(index);
      }
    }
    return static_cast<Mode>(0);
  }
}

RO_PLUGIN_EXPORT void RoPlugin_Shutdown(const RoHostApi*) {
  if (g_languageChanged) {
    g_language = g_savedLanguage;
    g_textCodePage = g_savedCodePage;
    g_serverLanguage = g_savedServerLanguage;
    g_inlineCharset = g_savedInlineCharset;
  }
  // The fonts created meanwhile, as FontCache's destructor frees them.
  for (const FontEntry& entry : g_fontCache.m_fonts) {
    DeleteObject(entry.font);
    entry.RemovePrivateFont();
  }
  g_fontCache.m_fonts.clear();
  g_fontCache.m_fonts.swap(g_gameFonts);
  for (const std::string& path : g_addedFonts) {
    RemoveFontResourceExA(path.c_str(), FR_PRIVATE, nullptr);
  }
  for (const EmbeddedFont& font : g_skippedFonts) {
    g_originalLoadEmbedFont(font.reference, font.name, font.option);
  }
  RepaintText();
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }

  const char* face = host->SettingString(kName, "FontName");
  g_face = face[0] != '\0' ? face : nullptr;

  static const char* const heightModes[] = {"Unchanged", "Character", "Cell", "Offset", "Limits"};
  g_heightMode = ParseMode<HeightMode>(host->SettingString(kName, "HeightMode"), heightModes);
  g_height = static_cast<int>(host->SettingInt(kName, "Height"));
  g_heightOffset = static_cast<int>(host->SettingInt(kName, "HeightOffset"));
  g_heightMin = static_cast<int>(host->SettingInt(kName, "HeightMin"));
  g_heightMax = static_cast<int>(host->SettingInt(kName, "HeightMax"));

  static const char* const weightModes[] = {"Unchanged", "All", "Offset", "Separate"};
  g_weightMode = ParseMode<WeightMode>(host->SettingString(kName, "WeightMode"), weightModes);
  g_weight = static_cast<int>(host->SettingInt(kName, "Weight"));
  g_weightOffset = static_cast<int>(host->SettingInt(kName, "WeightOffset"));
  g_normalWeight = static_cast<int>(host->SettingInt(kName, "NormalWeight"));
  g_boldWeight = static_cast<int>(host->SettingInt(kName, "BoldWeight"));

  SampleValues();

  const char* charset = host->SettingString(kName, "Charset");
  for (const Charset& entry : kCharsets) {
    if (std::strcmp(charset, entry.name) == 0) {
      g_charset = entry.value;
    }
  }

  g_codePage = static_cast<int>(host->SettingInt(kName, "CodePage"));
  struct LanguageEntry {
    const char* name;
    int serviceType;
  };
  static const LanguageEntry kLanguages[] = {
    {"Korean", 0}, {"Japanese", 2}, {"ChineseSimplified", 3}, {"ChineseTraditional", 4}, {"Thai", 5},
    {"Western", 12}, {"Cyrillic", 14}, {"Vietnamese", 15}, {"Arabic", 19},
  };
  const char* language = host->SettingString(kName, "TextLanguage");
  for (const LanguageEntry& entry : kLanguages) {
    if (language != nullptr && std::strcmp(language, entry.name) == 0) {
      g_textServiceType = entry.serviceType;
    }
  }
  if (g_textServiceType >= 0 && !ro::Hook(host, &InitializeLanguage, &InitializeLanguageHook, g_originalInitializeLanguage, kName)) {
    return false;
  }

  g_italic = host->SettingBool(kName, "Italic");
  const bool fonts = g_italic || g_face || g_heightMode != HeightMode::Unchanged || g_weightMode != WeightMode::Unchanged || g_charset >= 0;
  if (fonts && !(ro::Hook(host, &FontEntry::CreateSystemFont, &FontEntryHook::CreateSystemFont, g_originalCreateSystemFont, kName) &&
                 ro::HookSystem(host, "gdi32.dll", "CreateFontA", &CreateFontHook, g_originalCreateFontA, kName))) {
    return false;
  }

  if (g_codePage >= 0) {
    if ((g_textServiceType < 0 && !ro::Hook(host, &InitializeLanguage, &InitializeLanguageHook, g_originalInitializeLanguage, kName)) ||
        !ro::Hook(host, &LanguageCodePage, &LanguageCodePageHook, g_originalLanguageCodePage, kName)) {
      return false;
    }
    if (g_codePage != CP_UTF8 &&
        !ro::Hook(host, &UIChangeNameWnd::IsNameWithinLimit, &ChangeNameHook::IsNameWithinLimit, g_originalIsNameWithinLimit, kName)) {
      return false;
    }
  }

  const bool trueTypeFonts = host->SettingBool(kName, "TrueTypeFonts");
  const bool customFontsCharset = trueTypeFonts || host->SettingBool(kName, "CustomFontsCharset");
  g_customFontsCharset = customFontsCharset;
  if ((customFontsCharset || g_charset >= 0 || g_textServiceType == ServiceRussia) &&
      !ro::Hook(host, &TextContext::SetFont, &TextContextHook::SetFont, g_originalSetFont, kName)) {
    return false;
  }
  if (trueTypeFonts &&
      !(ro::Hook(host, &CSession::InitClientData, &SessionHook::InitClientData, g_originalInitClientData, kName) &&
        ro::Hook(host, &LoadEmbedFont, &LoadEmbedFontHook, g_originalLoadEmbedFont, kName) &&
        ro::HookSystem(host, "gdi32.dll", "CreateFontIndirectA", &CreateFontIndirectHook, g_originalCreateFontIndirectA, kName))) {
    return false;
  }

  if (hWnd) {  // the game is running: its language is set and it has created fonts
    if (g_textServiceType >= 0 || g_codePage >= 0) {
      ChangeLanguage();
    }
    if (trueTypeFonts) {
      AddTrueTypeFonts();
    }
    g_gameFonts.swap(g_fontCache.m_fonts);
    RepaintText();
  }

  host->Log("%s: face %s, height mode %d, weight mode %d, system charset %d, codepage %d, TrueType fonts %d, custom fonts charset %d",
            kName, g_face ? g_face : "(game)", static_cast<int>(g_heightMode), static_cast<int>(g_weightMode), g_charset,
            g_codePage, trueTypeFonts, customFontsCharset);
  return true;
}
