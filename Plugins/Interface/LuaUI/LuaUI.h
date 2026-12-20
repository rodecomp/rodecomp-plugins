// LuaUI: universal Lua-driven visual customization layer for Ragnarok Online windows.
// C++ retains 100% of window logic, networking, events, drag-and-drop, and state.
// Lua scripts under data/Interface/<window>/layout.lua customize geometry, images, colors, fonts, and visuals.
#ifndef RAGEXE_PLUGIN_LUAUI_LUAUI_H
#define RAGEXE_PLUGIN_LUAUI_LUAUI_H

#include "RoPlugin.h"
#include "UI/Window/WindowId.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class CBitmapRes;
class UIWindow;
class UIItemWnd;

namespace luaui {
  constexpr const char* kName = "LuaUI";

  struct Settings {
    bool enabled = true;
    std::string rootFolder = "Interface";
    std::string reloadCommand = "/reloadui";
    bool logDebug = false;
  };

  enum class BackgroundMode : int {
    Stretch = 0,
    Direct = 1,
    Tile = 2,
    NineSlice = 3,
    Cover = 4,
    Contain = 5,
  };

  inline std::uint8_t ColorAlpha(std::uint32_t color) {
    return static_cast<std::uint8_t>((color >> 24) & 0xFFu);
  }

  inline std::uint32_t ColorRGB(std::uint32_t color) {
    return color & 0x00FFFFFFu;
  }

  struct NineSlice {
    int left = 8;
    int top = 8;
    int right = 8;
    int bottom = 8;
  };

  enum class DecorKind : int {
    Image = 0,
    Rect = 1,
    Text = 2,
  };

  struct DecorElement {
    std::string name;
    DecorKind kind = DecorKind::Image;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    // Image fields
    std::string imagePath;
    bool transparent = true;
    // Rect / text fields
    std::uint32_t color = 0xFFFFFFFFu;
    bool hasBorder = false;
    std::uint32_t borderColor = 0xFF000000u;
    int borderThickness = 1;
    int radius = 0;
    // Text fields
    std::string text;
    int fontFamily = 0;
    int fontSize = 12;
    bool bold = false;
    bool italic = false;
    int align = 0; // 0=left, 1=center, 2=right
    bool hasOutline = false;
    std::uint32_t outlineColor = 0xFF000000u;
  };

  struct ItemGridStyle {
    bool configured = false;
    int originX = 40;
    int originY = 17;
    int cellWidth = 32;
    int cellHeight = 32;
    int gapX = 0;
    int gapY = 0;
    int iconOffsetX = 4;
    int iconOffsetY = 4;
    int rightMargin = 20;
    int bottomMargin = 21;
    int explicitColumns = 0; // 0 = auto
    int explicitRows = 0;    // 0 = auto
    std::string slotBitmap;
    std::string lockedSlotBitmap;
    std::string selectedBitmap;
    std::string hoverBitmap;
    bool hasSlotColor = false;
    std::uint32_t slotColor = 0;
    bool hasSlotBorderColor = false;
    std::uint32_t slotBorderColor = 0;
    int slotBorderThickness = 1;
    int slotRadius = 0;
    bool hasHoverColor = false;
    std::uint32_t hoverColor = 0;
    bool hasHoverBorderColor = false;
    std::uint32_t hoverBorderColor = 0;
    bool hasSelectedColor = false;
    std::uint32_t selectedColor = 0;
    bool hasSelectedBorderColor = false;
    std::uint32_t selectedBorderColor = 0;
    // Optional outer panel behind the entire grid
    bool hasPanelBgColor = false;
    std::uint32_t panelBgColor = 0;
    bool hasPanelBorderColor = false;
    std::uint32_t panelBorderColor = 0;
    int panelRadius = 0;
    int panelPadding = 0;
  };

  struct CardSlotsBadgeStyle {
    bool enabled = false;
    std::uint32_t emptyColor = 0xFFD8DEE9u;
    std::uint32_t filledColor = 0xFFF58D4Eu; // COLORREF BGR for #4E8DF5
    std::uint32_t borderColor = 0xFF6B778Cu;
    int size = 4;
    int gap = 1;
    int offsetX = 0;
    int offsetY = 0;
  };

  struct UnidentifiedBadgeStyle {
    bool enabled = false;
    std::string text = "?";
    std::uint32_t bgColor = 0xEE5C3BE8u;
    std::uint32_t borderColor = 0xFFFFFFFFu;
    std::uint32_t textColor = 0xFFFFFFFFu;
    int offsetX = 1;
    int offsetY = 1;
  };

  struct RefineBadgeStyle {
    bool enabled = false;
    std::uint32_t color = 0xFF33D4FFu; // warm gold in BGR
    std::uint32_t outlineColor = 0xFF000000u;
    int fontSize = 10;
    int offsetX = 1;
    int offsetY = 1;
  };

  enum class ItemShadowType : int {
    None = 0,
    Drop = 1,    // offset silhouette of the actual icon (ignoring magenta 0xFF00FF and alpha 0)
    Ellipse = 2, // soft oval shadow below the icon
  };

  struct ItemVisualStyle {
    bool configured = false;
    int iconSize = 24;
    ItemShadowType shadowType = ItemShadowType::None;
    std::uint32_t shadowColor = 0xBB000000u; // #000000BB
    int shadowOffsetX = 1;
    int shadowOffsetY = 2;
    int shadowBlur = 0; // 0 = sharp, 1..2 = soft box blur

    // Quantity text customization
    bool showQuantity = true;
    int qtyOffsetX = 0;
    int qtyOffsetY = 0;
    int qtyFontFamily = 0;
    int qtyFontSize = 11;
    bool qtyBold = false;
    std::uint32_t qtyColor = 0xFFFFFFFFu;
    bool qtyOutline = true;
    std::uint32_t qtyOutlineColor = 0xFF000000u;
    int qtyAlign = 2; // 0=left, 1=center, 2=right

    // Optional state tints
    bool hasDamagedTint = false;
    std::uint32_t damagedTint = 0x660000FFu;
    bool hasUnidentifiedTint = false;
    std::uint32_t unidentifiedTint = 0x66FF8800u;

    // Optional item slot badges
    CardSlotsBadgeStyle cardSlots;
    UnidentifiedBadgeStyle unidentifiedBadge;
    RefineBadgeStyle refineBadge;
  };

  struct CategoryEntry {
    std::string id;
    std::string label;
    std::string filter; // all, healing, usable, equip, weapon, armor, card, ammo, costume, shadow, pet, etc, favorite
    std::string iconPath;
    std::string activeIconPath;
  };

  struct CategoryGridStyle {
    bool enabled = false;
    int x = 10;
    int y = 32;
    int width = 340;
    int columns = 3;
    int rowHeight = 24;
    int gapX = 4;
    int gapY = 4;
    int radius = 5;
    bool hideNativeTabs = true;
    std::uint32_t bgColor = 0xFFF2F4F8u;
    std::uint32_t activeBgColor = 0xFFF58D4Eu;
    std::uint32_t hoverBgColor = 0xFFE8EEF8u;
    std::uint32_t borderColor = 0xFFD8DEE9u;
    std::uint32_t activeBorderColor = 0xFFE57835u;
    std::uint32_t textColor = 0xFF42362Cu;
    std::uint32_t activeTextColor = 0xFFFFFFFFu;
    std::uint32_t countColor = 0xFF8C7E70u;
    std::uint32_t activeCountColor = 0xFFE8EEF8u;
    int fontSize = 11;
    bool bold = false;
    bool showCount = true;
    int iconSize = 14;
    std::vector<CategoryEntry> categories;
  };

  struct SearchBarStyle {
    bool enabled = false;
    int x = 10;
    int y = 116;
    int width = 340;
    int height = 24;
    int radius = 6;
    std::uint32_t bgColor = 0xFFFFFFFFu;
    std::uint32_t focusBgColor = 0xFFFFFFFFu;
    std::uint32_t borderColor = 0xFFD8DEE9u;
    std::uint32_t focusBorderColor = 0xFFF58D4Eu;
    std::uint32_t textColor = 0xFF2B241Eu;
    std::uint32_t placeholderColor = 0xFFA59B90u;
    std::string placeholder = "Search items...";
    std::string iconPath;
    int fontSize = 11;
    bool clearButton = true;
  };

  struct WeightBarStyle {
    bool configured = false;
    bool visible = true;
    int x = 10;
    int y = 350;
    int width = 200;
    int height = 22;
    std::string iconPath;
    int iconSize = 14;
    bool showText = true;
    std::string textFormat; // optional printf-like or "{weight} / {max}" format
    bool showStatus = true;
    std::string statusNormal = "NORMAL";
    std::string statusWarn50 = "50%+";
    std::string statusWarn90 = "90%+";
    int barX = 0; // relative to x if hasBarOffset, or absolute if set
    int barY = 0;
    bool hasBarPos = false;
    int barWidth = 0; // 0 = auto from width
    int barHeight = 6;
    int barRadius = 3;
    std::uint32_t trackColor = 0xFFE2E8F0u;
    std::uint32_t normalColor = 0xFF66BB4Au; // green BGR
    std::uint32_t warn50Color = 0xFF2CB5F5u; // orange BGR
    std::uint32_t warn90Color = 0xFF4545EFu; // red BGR
    std::uint32_t textColor = 0xFF3A3028u;
    std::uint32_t statusColor = 0xFF48A038u;
    bool hasStatusColor = false;
    int fontSize = 11;
    bool bold = false;
    std::string thousandsSeparator = ",";
  };

  struct ZenyTextStyle {
    bool configured = false;
    bool visible = true;
    int x = 220;
    int y = 352;
    int width = 120;
    int align = 2; // 0=left, 2=right
    std::string iconPath;
    int iconSize = 14;
    int iconGap = 4;
    std::uint32_t color = 0xFF2E2620u;
    int fontSize = 12;
    bool bold = true;
    std::string thousandsSeparator = ",";
  };

  struct ItemCountTextStyle {
    bool configured = false;
    bool visible = true;
    bool hasPosition = false;
    int x = 35;
    int y = -15; // if < 0 and !hasPosition, relative to bottom; when set via Lua, exact coordinate
    int fontFamily = 0;
    int fontSize = 11;
    bool bold = false;
    std::uint32_t normalColor = 0xFF232323u;
    std::uint32_t fullColor = 0xFF0000FFu; // COLORREF BGR red + opaque alpha
    bool hasMaxColor = false;
    std::uint32_t maxColor = 0xFF000000u;
  };

  struct ScrollBarStyle {
    bool configured = false;
    bool hasTrackColor = false;
    std::uint32_t trackColor = 0;
    bool hasThumbColor = false;
    std::uint32_t thumbColor = 0;
    bool hasArrowColor = false;
    std::uint32_t arrowColor = 0;
    bool hasBorderColor = false;
    std::uint32_t borderColor = 0;
    std::string trackBitmap;
    std::string thumbBitmap;
    std::string upBitmap;
    std::string downBitmap;
  };

  struct BarGraphStyle {
    bool configured = false;
    bool hasFillColor = false;
    std::uint32_t fillColor = 0;
    bool hasBgColor = false;
    std::uint32_t bgColor = 0;
    std::string fillBitmap;
    std::string bgBitmap;
  };

  enum class TabDisplayMode : int {
    Text = 0,
    Icon = 1,
    Both = 2,
  };

  enum class TabTextDirection : int {
    Auto = 0,       // horizontal in horizontal tabs; stacked vertical in vertical tabs (unless horizontalTextInVertical)
    Horizontal = 1, // normal left-to-right ("Use")
    Vertical = 2,   // classic RO stacked letter-by-letter ("U\ns\ne")
    Rotate90 = 3,   // rotated 90 deg CCW (sideways, reading bottom-to-top)
    Rotate270 = 4,  // rotated 270 deg CCW / 90 deg CW (sideways, reading top-to-bottom)
  };

  struct TabIconEntry {
    std::string normalPath;
    std::string activePath;
  };

  struct TabStyle {
    bool configured = false;
    TabDisplayMode mode = TabDisplayMode::Text;
    TabTextDirection textDirection = TabTextDirection::Auto;
    int tabWidth = 0;   // 0 = auto
    int tabHeight = 0;  // 0 = auto
    int iconWidth = 16;
    int iconHeight = 16;
    int iconGap = 4;
    int spacing = 0;
    bool bold = false;
    bool horizontalTextInVertical = false; // allow horizontal text inside wide vertical tabs
    std::vector<TabIconEntry> icons;
  };

  struct ControlStyle {
    bool layoutApplied = false;
    bool active = false;

    // Background
    std::string backgroundPath;
    BackgroundMode backgroundMode = BackgroundMode::Stretch;
    bool backgroundTransparent = false;
    NineSlice backgroundSlice;
    float backgroundOpacity = 1.0f;
    bool hasBackgroundTint = false;
    std::uint32_t backgroundTint = 0;
    bool replaceBasePaint = false; // for generic UIWindow backgrounds

    bool hasBackgroundColor = false;
    std::uint32_t backgroundColor = 0;

    // Border (outer + optional inner border + corner radius)
    bool hasBorder = false;
    std::uint32_t borderColor = 0;
    int borderThickness = 1;
    bool borderRounded = false;
    int borderRadius = 0;
    bool hasInnerBorder = false;
    std::uint32_t innerBorderColor = 0;
    int innerBorderThickness = 1;

    // Titlebar / bottom bar / drag bar (frames & inventory)
    bool hasTitleBarVisible = false;
    bool titleBarVisible = true;
    bool hasBottomBarVisible = false;
    bool bottomBarVisible = true;
    bool hasCustomTitle = false;
    std::string customTitle;
    int titleX = 24;
    int titleY = 3;
    std::uint32_t titleColor = 0xFFFFFFFFu;
    int titleFontFamily = 0;
    int titleFontSize = 12;
    bool titleBold = false;
    bool hasDragBarHeight = false;
    int dragBarHeight = 17;

    // Size constraints
    bool hasSizeConstraints = false;
    int minWidth = 100;
    int minHeight = 80;
    int maxWidth = 1600;
    int maxHeight = 1200;

    // Explicit visibility override (prevents Paint from re-enabling hidden controls)
    bool hasVisibleOverride = false;
    bool visibleOverride = true;

    // Custom bitmaps for buttons / checkboxes / static bitmaps / resizers
    bool hasCustomBitmaps = false;
    std::string normalBitmap;
    std::string hoverBitmap;
    std::string pressedBitmap;
    std::string disabledBitmap;
    std::string checkedBitmap;
    std::string uncheckedBitmap;
    bool scaleBitmap = false;
    bool bitmapTransparent = true;

    // Custom button/checkbox text overlay
    bool hasTextColor = false;
    std::uint32_t textColor = 0;
    bool hasFont = false;
    int fontFamily = 0;
    int fontSize = 12;
    bool fontBold = false;
    bool fontItalic = false;

    // Component-specific styles
    ItemGridStyle itemGrid;
    ItemVisualStyle itemVisual;
    ItemCountTextStyle itemCountText;
    CategoryGridStyle categoryGrid;
    SearchBarStyle searchBar;
    WeightBarStyle weightBar;
    ZenyTextStyle zenyText;
    ScrollBarStyle scrollBar;
    BarGraphStyle barGraph;
    TabStyle tabStyle;

    // Decorative visual elements rendered in insertion order
    std::vector<DecorElement> decorations;
  };

  struct DefaultChildSnapshot {
    std::uint32_t uid = 0;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int visible = 1;
    std::uint32_t targetAlpha = 255;
    bool isTabControl = false;
    int tabLayout = 0;
    int tabHeight = 17;
    std::vector<std::string> tabLabels;
  };

  struct DefaultWindowSnapshot {
    std::uint32_t uid = 0;
    int windowId = -1;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int visible = 1;
    std::uint32_t targetAlpha = 255;
    std::vector<DefaultChildSnapshot> children;
  };

  extern const RoHostApi* g_host;
  extern Settings g_settings;

  // Logging helpers
  void LogInfo(const char* format, ...);
  void LogError(const char* format, ...);
  void LogDebug(const char* format, ...);
  void ChatPrint(const char* text, std::uint32_t color = 0x00FFFF);

  // Resource loading (external data/ first, GRF fallback)
  std::string NormalizeSlashes(const std::string& path);
  std::string BuildInterfacePath(const std::string& relativePath);
  bool ReadResourceBytes(const std::string& relativeOrDataPath, std::vector<char>& outBytes, std::string* resolvedOut = nullptr);
  bool ResourceFileExists(const std::string& relativeOrDataPath);
  CBitmapRes* LoadCustomImage(const std::string& path);
  void ClearImageCache();

  // Drawing helpers on UIWindow::geometry.surface
  void FillRectAlpha(UIWindow* window, int x, int y, int width, int height, std::uint32_t color);
  void DrawRectOutlineAlpha(UIWindow* window, int x, int y, int width, int height, std::uint32_t color,
                            int thickness = 1);
  void FillRoundedRectAlpha(UIWindow* window, int x, int y, int width, int height, int radius, std::uint32_t color);
  void DrawRoundedRectOutlineAlpha(UIWindow* window, int x, int y, int width, int height, int radius,
                                   std::uint32_t color, int thickness = 1);
  void DrawRoundedRectAlpha(UIWindow* window, int x, int y, int width, int height, std::uint32_t color,
                            int thickness = 1);
  void DrawImage(UIWindow* window, CBitmapRes* bitmap, int x, int y, int width, int height, BackgroundMode mode,
                 bool transparent, const NineSlice& slice, float opacity = 1.0f);
  void DrawWindowBackground(UIWindow* window, const ControlStyle& style);
  void DrawBorder(UIWindow* window, std::uint32_t color, int thickness, bool rounded);
  void DrawWindowBorders(UIWindow* window, const ControlStyle& style);
  void DrawDecorations(UIWindow* window, const std::vector<DecorElement>& decorations);
  void DrawItemShadow(UIWindow* window, CBitmapRes* iconBmp, const std::string& cacheKey, int iconX, int iconY,
                      const ItemVisualStyle& style);
  void DrawItemIconStyled(UIWindow* window, CBitmapRes* iconBmp, int iconX, int iconY, int iconSize,
                          bool applyTint, std::uint32_t tintColor);
  bool PaintCustomControl(UIWindow* window, const ControlStyle& style);

  // Window & control registry, snapshots, and safe UID lookup
  void InitDefaultWindowMappings();
  void RegisterWindowFolder(int windowId, const std::string& folder);
  std::string FolderForWindowId(int windowId);
  int WindowIdForFolder(const std::string& folder);
  UIWindow* LookupWindowById(int windowId);
  UIWindow* FindLiveWindowByUid(std::uint32_t uid);
  void RegisterKnownControlNames(UIWindow* root);
  void SetControlName(std::uint32_t uid, const std::string& name);
  std::string GetControlName(std::uint32_t uid);
  std::string GetCleanTypeName(UIWindow* window);
  UIWindow* FindChildById(UIWindow* root, int id);
  UIWindow* FindChildByName(UIWindow* root, const std::string& name);
  void CollectChildrenByType(UIWindow* root, const std::string& typeName, std::vector<UIWindow*>& out);
  void DumpWindowTree(UIWindow* root, int depth = 0);

  // Style store & snapshots
  ControlStyle* FindStyle(std::uint32_t uid);
  ControlStyle& GetOrCreateStyle(std::uint32_t uid);
  void ClearWindowStylesRecursive(UIWindow* root);
  void CaptureSnapshotIfNeeded(UIWindow* root, int windowId);
  void RestoreSnapshot(UIWindow* root);
  void OnWindowDestroyed(UIWindow* window);
  void OnAllWindowsReset();

  // Lua engine lifecycle & layout application
  bool InitLuaEngine();
  void ShutdownLuaEngine();
  void ApplyLayoutIfAvailable(UIWindow* window, int windowId);
  bool ReloadLayout(const std::string& targetName, std::string* errorOut = nullptr);
  void NotifyWindowResize(UIWindow* window, int width, int height);
  void NotifyWindowStateChange(UIWindow* window, int commandId);
  void OnLuaWindowDestroyed(std::uint32_t uid);
  void OnLuaWindowsReset();

  // Specialized Inventory (UIItemWnd) hooks
  bool InstallInventoryHooks(const RoHostApi* host);
  void RecalculateInventoryGrid(UIItemWnd* itemWnd, const ControlStyle& style);
  void SyncInventorySearchControl(UIItemWnd* itemWnd, const ControlStyle& style);
  void ResetInventorySearchControl(UIItemWnd* itemWnd);
  void ClearInventoryHoverState(std::uint32_t uid);
  void ClearAllInventoryHoverState();
}

#endif
