// Specialized hooks for UIItemWnd (Inventory) so Lua can fully customize its size, background, borders,
// titlebar, bottom bar, item grid coordinates/slot images/gaps/rounding, hover, category grid with live counts,
// real-time search bar, dynamic weight bar & Zeny footer, item shadows, badges, and count text while preserving
// 100% of the original C++ item logic, drag-and-drop, double-click, right-click, tooltips, sorting, and locking.
#include "LuaUI.h"

#include "Client/Session/Session.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Items/ItemType.h"
#include "Contents/Skin/SkinMgr.h"
#include "Contents/Tables/MessageTable.h"
#include "Render/DeviceContext/DeviceContext.h"
#include "Render/Textures/Texture.h"
#include "Render/Textures/TextureCache.h"
#include "Resource/Bitmap/BitmapResource.h"
#include "Resource/Bitmap/TextureNames.h"
#include "Resource/MSGSTRINGID.h"
#include "Resource/ResourceMgr.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Edit/ItemFilterEnums.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Items/UIItemWnd.h"
#include "UI/Layout/SnapMgr.h"
#include "UI/Lists/UIScrollBar.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIFrameWnd.h"
#include "UI/Window/UIResizer.h"
#include "UI/Window/UIWindowMgr.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

namespace luaui {
  namespace {
    constexpr std::uint32_t kCostumeLocationMask = 1024u | 2048u | 4096u | 8192u | 16384u;
    constexpr std::uint32_t kShadowLocationMask = 65536u | 131072u | 262144u | 524288u | 1048576u | 2097152u;

    void (UIItemWnd::*g_itemPaint)() = nullptr;
    int (UIItemWnd::*g_itemSendMsg)(UIWindow*, int, std::intptr_t, std::intptr_t, std::intptr_t, std::intptr_t) = nullptr;
    ITEM_INFO (UIItemWnd::*g_itemGetItemAt)(int, int) = nullptr;
    void (UIItemWnd::*g_itemOnLBtnDown)(int, int) = nullptr;
    void (UIFrameWnd::*g_itemOnMouseMove)(int, int) = nullptr;
    void (UIItemWnd::*g_itemOnProcess)() = nullptr;
    void (UIItemBaseWnd::*g_itemUpdateScrollBar)() = nullptr;

    struct InventoryRuntimeState {
      int hoveredSlot = -1;
      int activeCategoryIndex = 0;
      int hoveredCategoryIndex = -1;
      UIEditCtrl* searchEdit = nullptr; // owned by UIItemWnd::m_children; never delete manually in OnWindowDestroyed
      std::string lastSearchText;
      bool lastSearchFocused = false;
      int lastWeight = -1;
      int lastMaxWeight = -1;
      int lastZeny = -1;
      std::size_t lastInventorySize = 0;
    };

    std::unordered_map<std::uint32_t, InventoryRuntimeState> g_runtimeByUid;

    InventoryRuntimeState& GetRuntimeState(std::uint32_t uid) {
      return g_runtimeByUid[uid];
    }

    InventoryRuntimeState* FindRuntimeState(std::uint32_t uid) {
      auto it = g_runtimeByUid.find(uid);
      return it != g_runtimeByUid.end() ? &it->second : nullptr;
    }

    std::string ToLowerCopy(const std::string& input) {
      std::string out = input;
      for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
          ch = static_cast<char>(ch - 'A' + 'a');
        }
      }
      return out;
    }

    std::string FormatNumberWithSep(int value, const std::string& sep) {
      const bool negative = value < 0;
      unsigned long long absVal =
        negative ? static_cast<unsigned long long>(-static_cast<long long>(value)) : static_cast<unsigned long long>(value);
      std::string digits = std::to_string(absVal);
      if (sep.empty() || digits.size() <= 3) {
        return negative ? ("-" + digits) : digits;
      }
      std::string out;
      const std::size_t firstGroup = digits.size() % 3;
      std::size_t pos = 0;
      if (firstGroup > 0) {
        out.append(digits, 0, firstGroup);
        pos = firstGroup;
      }
      while (pos < digits.size()) {
        if (!out.empty()) out += sep;
        out.append(digits, pos, 3);
        pos += 3;
      }
      return negative ? ("-" + out) : out;
    }

    bool IsFilteredMode(const ControlStyle& style) {
      return style.categoryGrid.enabled || style.searchBar.enabled;
    }

    bool IsWeaponType(int type) {
      return type == TYPE_WEAPON || type == TYPE_BOW || type == TYPE_BOTHHAND || type == TYPE_GUN;
    }

    bool IsArmorType(int type) {
      return type == TYPE_ARMOR || type == TYPE_ARMORTM || type == TYPE_ARMORTB || type == TYPE_ARMORMB ||
             type == TYPE_ARMORTMB;
    }

    bool IsAmmoType(int type) {
      return type == TYPE_ARROW || type == TYPE_AMMO || type == TYPE_THROWWEAPON || type == TYPE_CANNONBALL;
    }

    bool IsCostumeItem(const ITEM_INFO& item) {
      return item.costume != 0 || (item.location & kCostumeLocationMask) != 0;
    }

    bool IsShadowItem(const ITEM_INFO& item) {
      return (item.location & kShadowLocationMask) != 0;
    }

    bool IsPetItem(const ITEM_INFO& item) {
      const int type = static_cast<int>(item.itemType);
      return type == TYPE_PETEGG || g_session.IsPetEgg(std::atoi(item.itemId.c_str())) != 0;
    }

    bool MatchesCategoryFilter(const ITEM_INFO& item, const std::string& filterRaw) {
      if (filterRaw.empty()) return true;
      const std::string f = ToLowerCopy(filterRaw);
      if (f == "all") return true;
      if (f == "favorite" || f == "fav" || f == "private") return item.placeEtcTab != 0;

      const int type = static_cast<int>(item.itemType);
      if (f == "healing" || f == "heal") return type == TYPE_HEAL;
      if (f == "usable" || f == "usables") {
        return type == TYPE_SCHANGE || type == TYPE_SPECIAL || type == TYPE_CASH_POINT_ITEM;
      }
      if (f == "consumable" || f == "consumables") {
        return type == TYPE_HEAL || type == TYPE_SCHANGE || type == TYPE_SPECIAL || type == TYPE_CASH_POINT_ITEM;
      }
      if (f == "costume" || f == "costumes") return IsCostumeItem(item);
      if (f == "shadow" || f == "shadows") return IsShadowItem(item);
      if (f == "weapon" || f == "weapons") return IsWeaponType(type) && !IsCostumeItem(item) && !IsShadowItem(item);
      if (f == "armor" || f == "armors") return IsArmorType(type) && !IsCostumeItem(item) && !IsShadowItem(item);
      if (f == "equip" || f == "equipment") {
        return (IsWeaponType(type) || IsArmorType(type)) && !IsCostumeItem(item) && !IsShadowItem(item);
      }
      if (f == "card" || f == "cards") return type == TYPE_CARD;
      if (f == "ammo" || f == "ammunition") return IsAmmoType(type);
      if (f == "pet" || f == "pets") return IsPetItem(item);
      if (f == "etc" || f == "misc") {
        if (type == TYPE_EVENT || type == TYPE_BARTER_CURRENCY || type == TYPE_UNKNOWN_21) return true;
        // Fallback: anything not covered by standard categories
        return type != TYPE_HEAL && type != TYPE_SCHANGE && type != TYPE_SPECIAL && type != TYPE_CASH_POINT_ITEM &&
               !IsWeaponType(type) && !IsArmorType(type) && type != TYPE_CARD && !IsAmmoType(type) && !IsPetItem(item);
      }
      return true;
    }

    bool MatchesSearchQuery(const ITEM_INFO& item, const std::string& lowerQuery) {
      if (lowerQuery.empty()) return true;
      if (ToLowerCopy(item.itemId).find(lowerQuery) != std::string::npos) {
        return true;
      }
      if (!item.displayName.empty() && ToLowerCopy(item.displayName).find(lowerQuery) != std::string::npos) {
        return true;
      }
      const std::string resolvedName = item.DisplayName(0);
      if (!resolvedName.empty() && ToLowerCopy(resolvedName).find(lowerQuery) != std::string::npos) {
        return true;
      }
      return false;
    }

    std::string GetActiveSearchQueryLower(std::uint32_t uid, const ControlStyle& style) {
      if (!style.searchBar.enabled) return {};
      if (const InventoryRuntimeState* state = FindRuntimeState(uid); state && state->searchEdit) {
        return ToLowerCopy(state->searchEdit->text);
      }
      return {};
    }

    void BuildVisibleItems(const UIItemWnd* inv, const ControlStyle& style, std::vector<ITEM_INFO>& out) {
      out.clear();
      if (!inv) return;

      if (!IsFilteredMode(style)) {
        out.reserve(inv->items.size());
        for (const ITEM_INFO& item : inv->items) {
          if (g_session.IsPetEgg(std::atoi(item.itemId.c_str())) && item.damaged) continue;
          out.push_back(item);
        }
        return;
      }

      std::string activeFilter = "all";
      if (style.categoryGrid.enabled && !style.categoryGrid.categories.empty()) {
        int activeIdx = 0;
        if (const InventoryRuntimeState* state = FindRuntimeState(inv->Uid())) {
          activeIdx = state->activeCategoryIndex;
        }
        activeIdx = std::clamp(activeIdx, 0, static_cast<int>(style.categoryGrid.categories.size()) - 1);
        activeFilter = style.categoryGrid.categories[static_cast<std::size_t>(activeIdx)].filter;
      }

      const std::string lowerQuery = GetActiveSearchQueryLower(inv->Uid(), style);

      out.reserve(g_session.m_inventoryItems.size());
      for (const ITEM_INFO& item : g_session.m_inventoryItems) {
        if (g_session.IsPetEgg(std::atoi(item.itemId.c_str())) && item.damaged) continue;
        if (!MatchesCategoryFilter(item, activeFilter)) continue;
        if (!MatchesSearchQuery(item, lowerQuery)) continue;
        out.push_back(item);
      }
    }

    void ComputeGridDimensions(const UIItemWnd* inv, const ControlStyle& style, int& originX, int& originY,
                               int& cellW, int& cellH, int& gapX, int& gapY, int& iconOffX, int& iconOffY, int& cols,
                               int& rows) {
      const ItemGridStyle& grid = style.itemGrid;
      originX = grid.configured ? grid.originX : 40;
      originY = grid.configured ? grid.originY : 17;
      cellW = grid.configured ? std::max(16, grid.cellWidth) : 32;
      cellH = grid.configured ? std::max(16, grid.cellHeight) : 32;
      gapX = grid.configured ? std::max(0, grid.gapX) : 0;
      gapY = grid.configured ? std::max(0, grid.gapY) : 0;
      iconOffX = grid.configured ? grid.iconOffsetX : 4;
      iconOffY = grid.configured ? grid.iconOffsetY : 4;

      const int rightMargin = grid.configured ? grid.rightMargin : 20;
      const int bottomMargin = grid.configured ? grid.bottomMargin : 21;
      const int stepX = cellW + gapX;
      const int stepY = cellH + gapY;

      if (grid.configured && grid.explicitColumns > 0) {
        cols = grid.explicitColumns;
      } else {
        cols = std::max(1, (inv->geometry.width - originX - rightMargin + gapX) / stepX);
      }

      if (grid.configured && grid.explicitRows > 0) {
        rows = grid.explicitRows;
      } else {
        rows = std::max(1, (inv->geometry.height - originY - bottomMargin + gapY) / stepY);
      }
    }

    void SyncFilteredScrollBar(UIItemWnd* inv, const ControlStyle& style) {
      if (!inv || !inv->scrollBar) return;
      int originX = 40, originY = 17, cellW = 32, cellH = 32, gapX = 0, gapY = 0, iconOffX = 4, iconOffY = 4;
      int cols = 1, visRows = 1;
      ComputeGridDimensions(inv, style, originX, originY, cellW, cellH, gapX, gapY, iconOffX, iconOffY, cols, visRows);
      inv->columns = cols;
      inv->visibleRows = visRows;

      std::vector<ITEM_INFO> visibleItems;
      BuildVisibleItems(inv, style, visibleItems);
      const int itemCount = static_cast<int>(visibleItems.size());
      const int totalRows = (itemCount > 0) ? ((itemCount + cols - 1) / cols) : 0;
      int overflow = totalRows - visRows;
      if (overflow < 0) overflow = 0;

      inv->scrollOverflow = overflow != 0 ? 1 : 0;
      if (overflow > 0) {
        inv->scrollBar->SetRange(overflow, visRows, totalRows);
        if (inv->scroll < 0) inv->scroll = 0;
        if (inv->scroll > overflow) inv->scroll = overflow;
        inv->scrollBar->SetPosition(inv->scroll);
      } else {
        inv->scroll = 0;
        inv->scrollBar->SetRange(0, visRows, totalRows);
      }
      inv->scrollBar->Invalidate();
    }

    int SlotIndexAt(const UIItemWnd* inv, const ControlStyle& style, int x, int y, int* outCol = nullptr,
                    int* outRow = nullptr) {
      int originX = 40, originY = 17, cellW = 32, cellH = 32, gapX = 0, gapY = 0, iconOffX = 4, iconOffY = 4;
      int cols = 0, rows = 0;
      ComputeGridDimensions(inv, style, originX, originY, cellW, cellH, gapX, gapY, iconOffX, iconOffY, cols, rows);

      if (x < originX || y < originY) {
        return -1;
      }
      const int stepX = cellW + gapX;
      const int stepY = cellH + gapY;
      const int relX = x - originX;
      const int relY = y - originY;
      const int col = relX / stepX;
      const int row = relY / stepY;
      const int inCellX = relX % stepX;
      const int inCellY = relY % stepY;

      if (col < 0 || col >= cols || row < 0 || row >= rows || inCellX >= cellW || inCellY >= cellH) {
        return -1;
      }
      if (outCol) *outCol = col;
      if (outRow) *outRow = row;
      return row * cols + col;
    }

    bool GetCategoryButtonRect(const CategoryGridStyle& cg, int index, int& outX, int& outY, int& outW, int& outH) {
      if (!cg.enabled || cg.categories.empty() || index < 0 ||
          index >= static_cast<int>(cg.categories.size())) {
        return false;
      }
      const int cols = std::max(1, cg.columns);
      const int gapX = std::max(0, cg.gapX);
      const int gapY = std::max(0, cg.gapY);
      const int cellW = std::max(16, (cg.width - gapX * (cols - 1)) / cols);
      const int cellH = std::max(14, cg.rowHeight);
      const int col = index % cols;
      const int row = index / cols;
      outX = cg.x + col * (cellW + gapX);
      outY = cg.y + row * (cellH + gapY);
      outW = cellW;
      outH = cellH;
      return true;
    }

    int CategoryIndexAt(const CategoryGridStyle& cg, int x, int y) {
      if (!cg.enabled || cg.categories.empty()) return -1;
      const int count = static_cast<int>(cg.categories.size());
      for (int i = 0; i < count; ++i) {
        int bx = 0, by = 0, bw = 0, bh = 0;
        if (GetCategoryButtonRect(cg, i, bx, by, bw, bh)) {
          if (x >= bx && x < bx + bw && y >= by && y < by + bh) {
            return i;
          }
        }
      }
      return -1;
    }

    bool IsPointInSearchBar(const SearchBarStyle& sb, int x, int y) {
      return sb.enabled && x >= sb.x && x < sb.x + sb.width && y >= sb.y && y < sb.y + sb.height;
    }

    bool IsPointInSearchClear(const SearchBarStyle& sb, int x, int y) {
      if (!sb.enabled || !sb.clearButton) return false;
      const int btnSize = std::min(18, sb.height - 2);
      const int bx = sb.x + sb.width - btnSize - 4;
      const int by = sb.y + (sb.height - btnSize) / 2;
      return x >= bx && x < bx + btnSize && y >= by && y < by + btnSize;
    }

    bool HasHoverStyling(const ItemGridStyle& grid) {
      return !grid.hoverBitmap.empty() || grid.hasHoverColor || grid.hasHoverBorderColor;
    }

    void DrawMagnifyingGlass(UIWindow* window, int x, int y, std::uint32_t color) {
      // Crisp 10x10 vector magnifying glass icon (fallback when no external icon is set)
      DrawRoundedRectOutlineAlpha(window, x, y, 7, 7, 3, color, 1);
      FillRectAlpha(window, x + 6, y + 6, 2, 2, color);
      FillRectAlpha(window, x + 7, y + 7, 2, 2, color);
      FillRectAlpha(window, x + 8, y + 8, 2, 2, color);
    }

    void DrawCategoryGrid(UIItemWnd* inv, const CategoryGridStyle& cg, const InventoryRuntimeState* state) {
      if (!cg.enabled || cg.categories.empty()) return;
      const int count = static_cast<int>(cg.categories.size());
      const int activeIdx =
        std::clamp(state ? state->activeCategoryIndex : 0, 0, count - 1);
      const int hoverIdx = state ? state->hoveredCategoryIndex : -1;

      std::vector<int> counts(static_cast<std::size_t>(count), 0);
      if (cg.showCount) {
        for (const ITEM_INFO& item : g_session.m_inventoryItems) {
          if (g_session.IsPetEgg(std::atoi(item.itemId.c_str())) && item.damaged) continue;
          for (int i = 0; i < count; ++i) {
            if (MatchesCategoryFilter(item, cg.categories[static_cast<std::size_t>(i)].filter)) {
              ++counts[static_cast<std::size_t>(i)];
            }
          }
        }
      }

      const unsigned char bold = cg.bold ? 1 : 0;
      const int fontSize = std::max(8, cg.fontSize);

      for (int i = 0; i < count; ++i) {
        int bx = 0, by = 0, bw = 0, bh = 0;
        if (!GetCategoryButtonRect(cg, i, bx, by, bw, bh)) continue;

        const bool active = (i == activeIdx);
        const bool hovered = (!active && i == hoverIdx);
        const std::uint32_t bg = active ? cg.activeBgColor : (hovered ? cg.hoverBgColor : cg.bgColor);
        const std::uint32_t border = active ? cg.activeBorderColor : cg.borderColor;
        const std::uint32_t textCol = ColorRGB(active ? cg.activeTextColor : cg.textColor);
        const std::uint32_t countCol = ColorRGB(active ? cg.activeCountColor : cg.countColor);

        FillRoundedRectAlpha(inv, bx, by, bw, bh, cg.radius, bg);
        DrawRoundedRectOutlineAlpha(inv, bx, by, bw, bh, cg.radius, border, 1);

        const CategoryEntry& cat = cg.categories[static_cast<std::size_t>(i)];
        int cursorX = bx + 6;
        const std::string& iconPath = (active && !cat.activeIconPath.empty()) ? cat.activeIconPath : cat.iconPath;
        if (!iconPath.empty()) {
          if (CBitmapRes* bmp = LoadCustomImage(iconPath)) {
            const int isz = std::clamp(cg.iconSize, 8, bh - 4);
            const int iy = by + (bh - isz) / 2;
            DrawImage(inv, bmp, cursorX, iy, isz, isz, BackgroundMode::Stretch, true, NineSlice{});
            cursorX += isz + 4;
          }
        }

        const int textY = by + std::max(0, (bh - fontSize) / 2);
        if (!cat.label.empty()) {
          inv->DrawTextAt(cursorX, textY, cat.label.c_str(), 0, 0, fontSize, textCol, bold, 0);
        }

        if (cg.showCount) {
          char numBuf[16];
          std::snprintf(numBuf, sizeof(numBuf), "%d", counts[static_cast<std::size_t>(i)]);
          const int numW = inv->TextWidth(numBuf, 0, 0, fontSize, 0, 0);
          inv->DrawTextAt(bx + bw - numW - 6, textY, numBuf, 0, 0, fontSize, countCol, 0, 0);
        }
      }
    }

    void DrawSearchBar(UIItemWnd* inv, const SearchBarStyle& sb, const InventoryRuntimeState* state) {
      if (!sb.enabled) return;
      UIEditCtrl* edit = state ? state->searchEdit : nullptr;
      const bool focused = (edit != nullptr && g_windowMgr.inputWindow == edit);
      const bool hasText = (edit != nullptr && !edit->text.empty());

      const std::uint32_t bg = focused ? sb.focusBgColor : sb.bgColor;
      const std::uint32_t border = focused ? sb.focusBorderColor : sb.borderColor;
      FillRoundedRectAlpha(inv, sb.x, sb.y, sb.width, sb.height, sb.radius, bg);
      DrawRoundedRectOutlineAlpha(inv, sb.x, sb.y, sb.width, sb.height, sb.radius, border, 1);

      int textLeft = sb.x + 8;
      if (!sb.iconPath.empty()) {
        if (CBitmapRes* iconBmp = LoadCustomImage(sb.iconPath)) {
          const int isz = std::min(14, sb.height - 6);
          DrawImage(inv, iconBmp, sb.x + 6, sb.y + (sb.height - isz) / 2, isz, isz, BackgroundMode::Stretch, true,
                    NineSlice{});
          textLeft = sb.x + isz + 10;
        }
      } else {
        DrawMagnifyingGlass(inv, sb.x + 7, sb.y + std::max(2, (sb.height - 10) / 2), sb.placeholderColor);
        textLeft = sb.x + 22;
      }

      if (!hasText && !sb.placeholder.empty()) {
        const int py = sb.y + std::max(0, (sb.height - sb.fontSize) / 2);
        inv->DrawTextAt(textLeft, py, sb.placeholder.c_str(), 0, 0, sb.fontSize, ColorRGB(sb.placeholderColor), 0, 0);
      }

      if (sb.clearButton && hasText) {
        const int cy = sb.y + std::max(0, (sb.height - sb.fontSize) / 2);
        inv->DrawTextAt(sb.x + sb.width - 14, cy, "x", 0, 0, sb.fontSize, ColorRGB(sb.placeholderColor), 1, 0);
      }
    }

    void DrawWeightBar(UIItemWnd* inv, const WeightBarStyle& wb) {
      if (!wb.configured || !wb.visible) return;
      const int weight = std::max(0, g_session.m_weight);
      const int maxWeight = std::max(0, g_session.m_maxWeight);
      const int percent = (maxWeight > 0) ? (weight * 100 / maxWeight) : 0;

      std::uint32_t barColor = wb.normalColor;
      const std::string* statusLabel = &wb.statusNormal;
      if (percent >= 90) {
        barColor = wb.warn90Color;
        statusLabel = &wb.statusWarn90;
      } else if (percent >= 50) {
        barColor = wb.warn50Color;
        statusLabel = &wb.statusWarn50;
      }

      const unsigned char bold = wb.bold ? 1 : 0;
      const int fontSize = std::max(8, wb.fontSize);
      int curX = wb.x;

      if (!wb.iconPath.empty()) {
        if (CBitmapRes* bmp = LoadCustomImage(wb.iconPath)) {
          const int isz = std::clamp(wb.iconSize, 8, 24);
          DrawImage(inv, bmp, curX, wb.y + std::max(0, (wb.height - isz) / 2), isz, isz, BackgroundMode::Stretch, true,
                    NineSlice{});
          curX += isz + 4;
        }
      }

      const std::string wStr = FormatNumberWithSep(weight, wb.thousandsSeparator);
      const std::string maxStr = FormatNumberWithSep(maxWeight, wb.thousandsSeparator);
      std::string displayText;
      if (!wb.textFormat.empty()) {
        displayText = wb.textFormat;
        auto replaceAll = [&](const char* token, const std::string& val) {
          std::size_t pos = 0;
          const std::size_t tlen = std::strlen(token);
          while ((pos = displayText.find(token, pos)) != std::string::npos) {
            displayText.replace(pos, tlen, val);
            pos += val.size();
          }
        };
        replaceAll("{weight}", wStr);
        replaceAll("{max}", maxStr);
        replaceAll("{percent}", std::to_string(percent));
      } else {
        displayText = wStr + " / " + maxStr;
      }

      const int textY = wb.y;
      int textW = 0;
      if (wb.showText) {
        inv->DrawTextAt(curX, textY, displayText.c_str(), 0, 0, fontSize, ColorRGB(wb.textColor), bold, 0);
        textW = inv->TextWidth(displayText.c_str(), 0, 0, fontSize, bold, 0);
      }
      if (wb.showStatus && statusLabel && !statusLabel->empty()) {
        const std::uint32_t stCol =
          ColorRGB((percent >= 50 || !wb.hasStatusColor) ? barColor : wb.statusColor);
        const int stX = wb.showText ? (curX + textW + 10) : curX;
        inv->DrawTextAt(stX, textY, statusLabel->c_str(), 0, 0, fontSize, stCol, 0, 0);
      }

      const int bx = wb.hasBarPos ? (wb.x + wb.barX) : curX;
      const int by = wb.hasBarPos ? (wb.y + wb.barY) : (wb.y + fontSize + 5);
      const int bw = wb.barWidth > 0 ? wb.barWidth : std::max(96, textW);
      const int bh = std::max(2, wb.barHeight);

      FillRoundedRectAlpha(inv, bx, by, bw, bh, wb.barRadius, wb.trackColor);
      const float ratio = (maxWeight > 0) ? std::clamp(static_cast<float>(weight) / static_cast<float>(maxWeight), 0.0f, 1.0f)
                                          : 0.0f;
      const int fillW = static_cast<int>(static_cast<float>(bw) * ratio + 0.5f);
      if (fillW > 0) {
        FillRoundedRectAlpha(inv, bx, by, std::max(fillW, std::min(bw, bh)), bh, wb.barRadius, barColor);
      }
    }

    void DrawZenyText(UIItemWnd* inv, const ZenyTextStyle& zt) {
      if (!zt.configured || !zt.visible) return;
      const std::string zenyStr = FormatNumberWithSep(g_session.m_zeny, zt.thousandsSeparator);
      const unsigned char bold = zt.bold ? 1 : 0;
      const int fontSize = std::max(8, zt.fontSize);
      const int textW = inv->TextWidth(zenyStr.c_str(), 0, 0, fontSize, bold, 0);

      CBitmapRes* iconBmp = !zt.iconPath.empty() ? LoadCustomImage(zt.iconPath) : nullptr;
      const int isz = iconBmp ? std::clamp(zt.iconSize, 8, 24) : 12;
      const int gap = std::max(0, zt.iconGap);
      const int totalW = isz + gap + textW;

      int startX = zt.x;
      if (zt.align == 2) {
        startX = zt.x + std::max(0, zt.width - totalW);
      } else if (zt.align == 1) {
        startX = zt.x + std::max(0, (zt.width - totalW) / 2);
      }

      if (iconBmp) {
        DrawImage(inv, iconBmp, startX, zt.y + std::max(0, (fontSize - isz) / 2), isz, isz, BackgroundMode::Stretch,
                  true, NineSlice{});
      } else {
        // Subtle gold coin fallback badge when no icon image is specified
        const int cy = zt.y + std::max(0, (fontSize - isz) / 2);
        FillRoundedRectAlpha(inv, startX, cy, isz, isz, isz / 2, 0xFF2CC5F5u); // gold in BGR
        DrawRoundedRectOutlineAlpha(inv, startX, cy, isz, isz, isz / 2, 0xFF158AC4u, 1);
      }
      inv->DrawTextAt(startX + isz + gap, zt.y, zenyStr.c_str(), 0, 0, fontSize, ColorRGB(zt.color), bold, 0);
    }

    void DrawItemBadges(UIItemWnd* inv, const ITEM_INFO& item, int sx, int sy, int cellW, int cellH,
                        const ItemVisualStyle& vis) {
      // 1. Unidentified badge [?] (top-left)
      if (vis.unidentifiedBadge.enabled && item.identified == 0) {
        const auto& ub = vis.unidentifiedBadge;
        const int bw = 11;
        const int bh = 11;
        const int bx = sx + ub.offsetX;
        const int by = sy + ub.offsetY;
        FillRoundedRectAlpha(inv, bx, by, bw, bh, 3, ub.bgColor);
        DrawRoundedRectOutlineAlpha(inv, bx, by, bw, bh, 3, ub.borderColor, 1);
        const char* txt = ub.text.empty() ? "?" : ub.text.c_str();
        const int tw = inv->TextWidth(txt, 0, 0, 9, 1, 0);
        inv->DrawTextAt(bx + std::max(1, (bw - tw) / 2), by + 1, txt, 0, 0, 9, ColorRGB(ub.textColor), 1, 0);
      }

      // 2. Refine badge (+7, +10, etc.) (top-left)
      if (vis.refineBadge.enabled && item.refiningLevel > 0) {
        const auto& rb = vis.refineBadge;
        char refBuf[16];
        std::snprintf(refBuf, sizeof(refBuf), "+%d", item.refiningLevel);
        const int rx = sx + rb.offsetX;
        const int ry = sy + rb.offsetY;
        const std::uint32_t outRgb = ColorRGB(rb.outlineColor);
        inv->DrawTextAt(rx + 1, ry, refBuf, 0, 0, rb.fontSize, outRgb, 1, 0);
        inv->DrawTextAt(rx - 1, ry, refBuf, 0, 0, rb.fontSize, outRgb, 1, 0);
        inv->DrawTextAt(rx, ry + 1, refBuf, 0, 0, rb.fontSize, outRgb, 1, 0);
        inv->DrawTextAt(rx, ry - 1, refBuf, 0, 0, rb.fontSize, outRgb, 1, 0);
        inv->DrawTextAt(rx, ry, refBuf, 0, 0, rb.fontSize, ColorRGB(rb.color), 1, 0);
      }

      // 3. Card slot indicators (bottom-right) for equipment with slots > 0
      if (vis.cardSlots.enabled && item.IsEquipment()) {
        const int slotCount = std::clamp(item.SlotCount(), 0, 4);
        if (slotCount > 0) {
          const auto& cs = vis.cardSlots;
          const int sz = std::clamp(cs.size, 3, 8);
          const int gap = std::max(0, cs.gap);
          const int totalW = slotCount * sz + (slotCount - 1) * gap;
          const int startX = sx + cellW - totalW - 2 + cs.offsetX;
          const int startY = sy + cellH - sz - 2 + cs.offsetY;
          for (int k = 0; k < slotCount; ++k) {
            const int cx = startX + k * (sz + gap);
            const bool filled = (item.cards[k] != 0);
            FillRectAlpha(inv, cx, startY, sz, sz, filled ? cs.filledColor : cs.emptyColor);
            DrawRectOutlineAlpha(inv, cx, startY, sz, sz, cs.borderColor, 1);
          }
        }
      }
    }

    struct ItemWndHook : UIItemWnd {
      void PaintDetour() {
        const ControlStyle* style = FindStyle(this->Uid());
        if (!style || !style->layoutApplied) {
          (this->*g_itemPaint)();
          return;
        }

        // Keep native tabs hidden when custom category grid requests it
        if (this->tabs && style->categoryGrid.enabled && style->categoryGrid.hideNativeTabs) {
          this->tabs->Show(WINDOW_HIDDEN);
        }

        // Minimized state (collapsed to titlebar)
        const int collapsedH = style->hasDragBarHeight ? style->dragBarHeight : 17;
        if (this->geometry.height <= collapsedH) {
          const bool drawTitleBar = !style->hasTitleBarVisible || style->titleBarVisible;
          if (drawTitleBar) {
            this->DrawTitleBar(true, style->hasCustomTitle ? "" : LookupMessage(MSI_ITEM), 0);
          } else {
            this->ClearSurface(0xFFFF00FFu);
            DrawWindowBackground(this, *style);
          }
          if (style->hasCustomTitle) {
            this->DrawTextAt(style->titleX, style->titleY, style->customTitle.c_str(), 0, style->titleFontFamily,
                             style->titleFontSize, ColorRGB(style->titleColor), style->titleBold ? 1 : 0, 0);
          }
          DrawWindowBorders(this, *style);
          return;
        }

        const bool hasCustomBg = !style->backgroundPath.empty() || style->hasBackgroundColor || style->hasBackgroundTint;
        const bool drawTitleBar = style->hasTitleBarVisible ? style->titleBarVisible : !hasCustomBg;
        const bool drawBottomBar = style->hasBottomBarVisible ? style->bottomBarVisible : !hasCustomBg;

        // 1. Background
        if (hasCustomBg) {
          this->ClearSurface(0xFFFF00FFu);
          DrawWindowBackground(this, *style);
          if (drawTitleBar) {
            this->DrawTitleBar(true, style->hasCustomTitle ? "" : LookupMessage(MSI_ITEM), 0);
          }
          if (drawBottomBar) {
            this->DrawButtonBar(0, 0, 1);
          }
        } else {
          if (drawTitleBar) {
            this->DrawTitleBar(true, style->hasCustomTitle ? "" : LookupMessage(MSI_ITEM), 0);
          } else {
            this->ClearSurface(0xFFFF00FFu);
          }

          {
            unsigned red = 255, green = 255, blue = 255;
            if (this->categoryFilter == INVENTORY_ITEM_TAB_PRIVATE && g_session.m_blockPrivateTab == 1) {
              g_skinInfo.PaletteChannels(0, 8, red, green, blue);
            } else {
              g_skinInfo.PaletteChannels(2, 2, red, green, blue);
            }
            const int innerW = std::max(0, this->geometry.width - 2);
            const int innerH = std::max(0, this->geometry.height - 38);
            if (innerW > 0 && innerH > 0) {
              this->FillRegion(1, 17, innerW, innerH, RGB(red, green, blue));
            }
          }

          int rows = (this->geometry.height - 38) / 8 + ((this->geometry.height - 38) % 8 != 0);
          if (this->geometry.height > 120) {
            for (int i = 0; i < rows; ++i) {
              auto* left = static_cast<CBitmapRes*>(
                ResourceMgr::Instance().Load(Resolve("유저인터페이스\\basic_interface\\itemwin_left.bmp")));
              if (left) {
                this->DrawBitmap(0, i * 8 + 17, left, false);
              }
            }
          }
          for (int i = 0; i < rows; ++i) {
            auto* right = static_cast<CBitmapRes*>(
              ResourceMgr::Instance().Load(Resolve("유저인터페이스\\basic_interface\\itemwin_right.bmp")));
            if (right) {
              this->DrawBitmap(this->geometry.width - right->image.width, i * 8 + 17, right, false);
            }
          }

          if (drawBottomBar) {
            this->DrawButtonBar(0, 0, 1);
          }
          this->FillRegion(20, 17, 1, this->geometry.height - 38, 0xC0C0C0);
          this->FillRegion(18, this->geometry.height - 21, 2, 1, 0xFFFFFF);
        }

        // Decorative background elements (panels, dividers, icons, labels) drawn BEFORE custom title
        DrawDecorations(this, style->decorations);

        // Optional custom title text (drawn on top of header_bg decoration so it stays crisp)
        if (style->hasCustomTitle) {
          this->DrawTextAt(style->titleX, style->titleY, style->customTitle.c_str(), 0, style->titleFontFamily,
                           style->titleFontSize, ColorRGB(style->titleColor), style->titleBold ? 1 : 0, 0);
        }

        // 2. Preserve original private-tab control visibility/enable logic (respecting explicit Lua Hide overrides)
        if (this->filterWindow) {
          const ControlStyle* fwStyle = FindStyle(this->filterWindow->Uid());
          if (!fwStyle || !fwStyle->hasVisibleOverride) {
            if (!style->categoryGrid.enabled && this->categoryFilter == INVENTORY_ITEM_TAB_PRIVATE &&
                g_session.m_blockPrivateTab == 1) {
              this->filterWindow->Show(WINDOW_VISIBLE);
            } else {
              this->filterWindow->Show(WINDOW_HIDDEN);
            }
          }
        }
        if (this->dealLockButton) {
          const ControlStyle* btnStyle = FindStyle(this->dealLockButton->Uid());
          if (!btnStyle || !btnStyle->hasVisibleOverride) {
            this->dealLockButton->Enable(this->categoryFilter == INVENTORY_ITEM_TAB_PRIVATE ? 1 : 0);
          }
        }
        if (this->filterButton) {
          const ControlStyle* btnStyle = FindStyle(this->filterButton->Uid());
          if (!btnStyle || !btnStyle->hasVisibleOverride) {
            this->filterButton->Enable(this->categoryFilter == INVENTORY_ITEM_TAB_PRIVATE ? 1 : 0);
          }
        }

        const InventoryRuntimeState* state = FindRuntimeState(this->Uid());

        // 2b. Custom Category Grid & Live Search Bar
        DrawCategoryGrid(this, style->categoryGrid, state);
        DrawSearchBar(this, style->searchBar, state);

        // 3. Item grid & slot frames (with optional outer panel, gap, rounding, translucent colors, and hover)
        int originX = 40, originY = 17, cellW = 32, cellH = 32, gapX = 0, gapY = 0, iconOffX = 4, iconOffY = 4;
        int slotColumns = 0, slotRows = 0;
        ComputeGridDimensions(this, *style, originX, originY, cellW, cellH, gapX, gapY, iconOffX, iconOffY, slotColumns,
                              slotRows);
        this->columns = slotColumns;
        this->visibleRows = slotRows;

        const int stepX = cellW + gapX;
        const int stepY = cellH + gapY;
        const int borderThick = std::max(1, style->itemGrid.slotBorderThickness);
        const int slotRadius = std::max(0, style->itemGrid.slotRadius);
        const int hoveredSlot = state ? state->hoveredSlot : -1;

        // Optional outer panel frame behind the entire slot grid
        if (style->itemGrid.hasPanelBgColor || style->itemGrid.hasPanelBorderColor) {
          const int pad = std::max(0, style->itemGrid.panelPadding);
          const int gridW = slotColumns * stepX - gapX;
          const int gridH = slotRows * stepY - gapY;
          const int px = originX - pad;
          const int py = originY - pad;
          const int pw = gridW + pad * 2;
          const int ph = gridH + pad * 2;
          if (style->itemGrid.hasPanelBgColor) {
            FillRoundedRectAlpha(this, px, py, pw, ph, style->itemGrid.panelRadius, style->itemGrid.panelBgColor);
          }
          if (style->itemGrid.hasPanelBorderColor) {
            DrawRoundedRectOutlineAlpha(this, px, py, pw, ph, style->itemGrid.panelRadius,
                                        style->itemGrid.panelBorderColor, 1);
          }
        }

        const bool privateLocked =
          (!style->categoryGrid.enabled && this->categoryFilter == INVENTORY_ITEM_TAB_PRIVATE &&
           g_session.m_blockPrivateTab == 1);
        CBitmapRes* customSlot =
          !style->itemGrid.slotBitmap.empty() ? LoadCustomImage(style->itemGrid.slotBitmap) : nullptr;
        CBitmapRes* customLockedSlot =
          !style->itemGrid.lockedSlotBitmap.empty() ? LoadCustomImage(style->itemGrid.lockedSlotBitmap) : nullptr;
        CBitmapRes* customSelected =
          !style->itemGrid.selectedBitmap.empty() ? LoadCustomImage(style->itemGrid.selectedBitmap) : nullptr;
        CBitmapRes* customHover =
          !style->itemGrid.hoverBitmap.empty() ? LoadCustomImage(style->itemGrid.hoverBitmap) : nullptr;

        for (int r = 0; r < slotRows; ++r) {
          for (int c = 0; c < slotColumns; ++c) {
            const int sx = originX + c * stepX;
            const int sy = originY + r * stepY;
            const int slotIdx = r * slotColumns + c;

            if (privateLocked && customLockedSlot) {
              DrawImage(this, customLockedSlot, sx, sy, cellW, cellH, BackgroundMode::Stretch, true, NineSlice{});
            } else if (!privateLocked && customSlot) {
              DrawImage(this, customSlot, sx, sy, cellW, cellH, BackgroundMode::Stretch, true, NineSlice{});
            } else if (style->itemGrid.hasSlotColor || style->itemGrid.hasSlotBorderColor) {
              if (style->itemGrid.hasSlotColor) {
                FillRoundedRectAlpha(this, sx, sy, cellW, cellH, slotRadius, style->itemGrid.slotColor);
              }
              if (style->itemGrid.hasSlotBorderColor && style->itemGrid.slotBorderThickness > 0) {
                DrawRoundedRectOutlineAlpha(this, sx, sy, cellW, cellH, slotRadius, style->itemGrid.slotBorderColor,
                                            borderThick);
              }
            } else if (privateLocked) {
              auto* lockBmp = static_cast<CBitmapRes*>(
                ResourceMgr::Instance().Load(Resolve("유저인터페이스\\inventory\\itemwin_mid_lock.bmp")));
              this->DrawBitmap(sx, sy, lockBmp, false);
            } else {
              this->DrawItemSlotFrame(sx, sy);
            }

            if (slotIdx == hoveredSlot) {
              if (customHover) {
                DrawImage(this, customHover, sx, sy, cellW, cellH, BackgroundMode::Stretch, true, NineSlice{});
              }
              if (style->itemGrid.hasHoverColor) {
                FillRoundedRectAlpha(this, sx, sy, cellW, cellH, slotRadius, style->itemGrid.hoverColor);
              }
              if (style->itemGrid.hasHoverBorderColor) {
                DrawRoundedRectOutlineAlpha(this, sx, sy, cellW, cellH, slotRadius, style->itemGrid.hoverBorderColor,
                                            borderThick);
              }
            }
          }
        }

        // Unified filtered item list (shared with GetItemAtDetour & UpdateScrollBarDetour)
        std::vector<ITEM_INFO> visibleItems;
        BuildVisibleItems(this, *style, visibleItems);
        const int startIndex = std::max(0, this->scroll * this->columns);
        const int maxVisible = this->visibleRows * this->columns;
        const int totalItems = static_cast<int>(visibleItems.size());

        // 4. Selected / newly-obtained item highlight
        for (int visIdx = 0; visIdx < maxVisible && (startIndex + visIdx) < totalItems; ++visIdx) {
          const ITEM_INFO& item = visibleItems[static_cast<std::size_t>(startIndex + visIdx)];
          if (!item.selected) continue;
          const int sx = originX + (visIdx % this->columns) * stepX;
          const int sy = originY + (visIdx / this->columns) * stepY;
          if (customSelected) {
            DrawImage(this, customSelected, sx, sy, cellW, cellH, BackgroundMode::Stretch, true, NineSlice{});
          } else if (style->itemGrid.hasSelectedColor || style->itemGrid.hasSelectedBorderColor) {
            if (style->itemGrid.hasSelectedColor) {
              FillRoundedRectAlpha(this, sx, sy, cellW, cellH, slotRadius, style->itemGrid.selectedColor);
            }
            if (style->itemGrid.hasSelectedBorderColor) {
              DrawRoundedRectOutlineAlpha(this, sx, sy, cellW, cellH, slotRadius, style->itemGrid.selectedBorderColor,
                                          borderThick);
            }
          } else if (privateLocked) {
            auto* bmp = static_cast<CBitmapRes*>(
              ResourceMgr::Instance().Load(Resolve("유저인터페이스\\inventory\\itemwin_new_lock.bmp")));
            this->DrawBitmap(sx, sy, bmp, false);
          } else {
            this->DrawNewItemMark(sx, sy);
          }
        }

        // 5. Render items, shadows, state tints, quantities, badges, grade icons, and swap indicators
        const ItemVisualStyle& vis = style->itemVisual;
        const int swapBoxSize = vis.configured ? vis.iconSize : 24;
        for (int visIdx = 0; visIdx < maxVisible && (startIndex + visIdx) < totalItems; ++visIdx) {
          const ITEM_INFO& item = visibleItems[static_cast<std::size_t>(startIndex + visIdx)];
          const int itemX = originX + (visIdx % this->columns) * stepX;
          const int itemY = originY + (visIdx / this->columns) * stepY;

          if (!vis.configured) {
            this->DrawItemAndQuantity(itemX + iconOffX, itemY + iconOffY, item, 0, 0);
          } else {
            char iconPath[128] = {};
            g_session.IconPath(item.itemId.c_str(), iconPath, item.identified != 0);
            auto* iconBmp = static_cast<CBitmapRes*>(ResourceMgr::Instance().Load(Resolve(iconPath)));

            if (vis.shadowType != ItemShadowType::None) {
              DrawItemShadow(this, iconBmp, iconPath, itemX + iconOffX, itemY + iconOffY, vis);
            }

            bool applyTint = false;
            std::uint32_t tintColor = 0;
            if (item.damaged != 0 && vis.hasDamagedTint) {
              applyTint = true;
              tintColor = vis.damagedTint;
            } else if (item.identified == 0 && vis.hasUnidentifiedTint) {
              applyTint = true;
              tintColor = vis.unidentifiedTint;
            }
            if (iconBmp) {
              DrawItemIconStyled(this, iconBmp, itemX + iconOffX, itemY + iconOffY, vis.iconSize, applyTint, tintColor);
            }

            // Item badges (card slots, unidentified [?], refine +N)
            DrawItemBadges(this, item, itemX, itemY, cellW, cellH, vis);

            // Custom quantity text
            if (vis.showQuantity && item.quantity != -1 && item.quantity != 0) {
              char qtyBuf[16];
              std::snprintf(qtyBuf, sizeof(qtyBuf), "%d", item.quantity);
              const unsigned char qBold = vis.qtyBold ? 1 : 0;
              const int textW = this->TextWidth(qtyBuf, 0, vis.qtyFontFamily, vis.qtyFontSize, qBold, 0);
              int qx = itemX + cellW - textW - 2 + vis.qtyOffsetX;
              if (vis.qtyAlign == 0) {
                qx = itemX + 2 + vis.qtyOffsetX;
              } else if (vis.qtyAlign == 1) {
                qx = itemX + (cellW - textW) / 2 + vis.qtyOffsetX;
              }
              const int qy = itemY + cellH - vis.qtyFontSize - 2 + vis.qtyOffsetY;

              if (vis.qtyOutline) {
                const std::uint32_t outRgb = ColorRGB(vis.qtyOutlineColor);
                this->DrawTextAt(qx + 1, qy, qtyBuf, 0, vis.qtyFontFamily, vis.qtyFontSize, outRgb, qBold, 0);
                this->DrawTextAt(qx - 1, qy, qtyBuf, 0, vis.qtyFontFamily, vis.qtyFontSize, outRgb, qBold, 0);
                this->DrawTextAt(qx, qy + 1, qtyBuf, 0, vis.qtyFontFamily, vis.qtyFontSize, outRgb, qBold, 0);
                this->DrawTextAt(qx, qy - 1, qtyBuf, 0, vis.qtyFontFamily, vis.qtyFontSize, outRgb, qBold, 0);
              }
              this->DrawTextAt(qx, qy, qtyBuf, 0, vis.qtyFontFamily, vis.qtyFontSize, ColorRGB(vis.qtyColor), qBold, 0);
            }
          }

          if (item.grade > 0) {
            char gradePath[128];
            std::snprintf(gradePath, sizeof(gradePath), "유저인터페이스\\grade_enchant\\grade_icon%d.bmp", item.grade);
            auto* gradeBmp = static_cast<CBitmapRes*>(ResourceMgr::Instance().Load(Resolve(gradePath)));
            this->DrawBitmap(itemX + iconOffX, itemY + iconOffY + 12, gradeBmp, true);
          }

          if (g_session.HasSwapEquipmentItem(item.itemIndex)) {
            CTexture* bgTex = g_texMgr.Load("유저인터페이스\\swap_equipment\\bg_change.bmp", 0, false, true, false);
            if (bgTex) {
              this->geometry.surface->DrawScaledSurface(itemX + iconOffX, itemY + iconOffY, swapBoxSize, swapBoxSize,
                                                        bgTex, bgTex->Width(), bgTex->Height(), 1.0f, 1.0f, 0x22FFFFFF,
                                                        false, 0, 0, 0, 0);
            }
            CTexture* icoTex = g_texMgr.Load("유저인터페이스\\swap_equipment\\ico_change.bmp", 0, false, true, false);
            if (icoTex) {
              this->geometry.surface->DrawScaledSurface(itemX + iconOffX, itemY + iconOffY, icoTex->Width(),
                                                        icoTex->Height(), icoTex, icoTex->Width(), icoTex->Height(),
                                                        1.0f, 1.0f, 0xFFFFFFFF, false, 0, 0, 0, 0);
            }
          }
        }

        // 6. Item count text (count / max), Weight Bar & Zeny Footer
        const ItemCountTextStyle& countStyle = style->itemCountText;
        if (!countStyle.configured || countStyle.visible) {
          const int count = g_session.GetNumInventoryItems() + g_session.CountDistinctEquippedItems() +
                            g_session.CountDistinctCostumeItems();
          const int maxCount = g_session.extraInventorySlots + 100;
          const int textX = countStyle.hasPosition ? countStyle.x : 35;
          const int textY = countStyle.hasPosition ? countStyle.y : (this->geometry.height - 15);
          const int fontFam = countStyle.configured ? countStyle.fontFamily : 0;
          const int fontSz = countStyle.configured ? countStyle.fontSize : 11;
          const unsigned char bold = countStyle.configured && countStyle.bold ? 1 : 0;
          const std::uint32_t countColor = ColorRGB(count >= maxCount ? countStyle.fullColor : countStyle.normalColor);
          const std::uint32_t maxColor = ColorRGB(countStyle.hasMaxColor ? countStyle.maxColor : countStyle.normalColor);

          char countBuf[32];
          char maxBuf[32];
          std::snprintf(countBuf, sizeof(countBuf), "%d", count);
          std::snprintf(maxBuf, sizeof(maxBuf), "/%d", maxCount);

          this->DrawTextAt(textX, textY, countBuf, 0, fontFam, fontSz, countColor, bold, 0);
          const int countW = this->TextWidth(countBuf, 0, fontFam, fontSz, bold, 0);
          this->DrawTextAt(textX + countW + 1, textY, maxBuf, 0, fontFam, fontSz, maxColor, bold, 0);
        }

        DrawWeightBar(this, style->weightBar);
        DrawZenyText(this, style->zenyText);

        // 7. Outer & optional inner window borders
        DrawWindowBorders(this, *style);
      }

      ITEM_INFO GetItemAtDetour(int x, int y) {
        const ControlStyle* style = FindStyle(this->Uid());
        if (!style || !style->layoutApplied || (!style->itemGrid.configured && !IsFilteredMode(*style))) {
          return (this->*g_itemGetItemAt)(x, y);
        }

        int col = -1, row = -1;
        if (SlotIndexAt(this, *style, x, y, &col, &row) < 0) {
          return ITEM_INFO(0);
        }

        std::vector<ITEM_INFO> visibleItems;
        BuildVisibleItems(this, *style, visibleItems);
        const int idx = this->scroll * this->columns + row * this->columns + col;
        if (idx >= 0 && idx < static_cast<int>(visibleItems.size())) {
          return visibleItems[static_cast<std::size_t>(idx)];
        }
        return ITEM_INFO(0);
      }

      int SendMsgDetour(UIWindow* sender, int message, std::intptr_t a, std::intptr_t b, std::intptr_t c,
                        std::intptr_t d) {
        const ControlStyle* style = FindStyle(this->Uid());
        if (!style || !style->layoutApplied) {
          return (this->*g_itemSendMsg)(sender, message, a, b, c, d);
        }

        // Handle resize drag cleanly without clamping to 320x240 or resetting Lua positions
        if (message == UM_RESIZE && a == RESIZE_BOTTOM_RIGHT) {
          int minW = style->hasSizeConstraints ? style->minWidth : 232;
          int minH = style->hasSizeConstraints ? style->minHeight : 140;
          int maxW = style->hasSizeConstraints ? style->maxWidth : 1200;
          int maxH = style->hasSizeConstraints ? style->maxHeight : 900;

          int width = std::clamp(static_cast<int>(b), minW, maxW);
          int height = std::clamp(static_cast<int>(c), minH, maxH);

          if (width != this->geometry.width || height != this->geometry.height) {
            this->Resize(width, height);
            this->expandedHeight = this->geometry.height;
            RecalculateInventoryGrid(this, *style);
            g_windowMgr.StoreSnapRectangle(this);
            NotifyWindowResize(this, this->geometry.width, this->geometry.height);
            if (const ControlStyle* refreshed = FindStyle(this->Uid())) {
              SyncInventorySearchControl(this, *refreshed);
            }
            this->InvalidateChildren();
          }
          return 0;
        }

        // Preserve minimize height if a custom drag bar height is set
        if (message == UM_COMMAND && a == ID_MINI && style->hasDragBarHeight) {
          const int prevH = this->geometry.height;
          const int barH = style->dragBarHeight;
          if (prevH <= barH) {
            this->Resize(this->geometry.width, this->expandedHeight);
          } else {
            this->expandedHeight = prevH;
            this->Resize(this->geometry.width, barH);
          }
          g_windowMgr.StoreSnapRectangle(this);
          g_windowMgr.Promote(this);
          const int delta = this->geometry.height - prevH;
          if (delta != 0) {
            g_snapMgr.MoveEdge(this, 0, delta, 3);
          }
          NotifyWindowStateChange(this, ID_MINI);
          this->InvalidateChildren();
          return 0;
        }

        const int result = (this->*g_itemSendMsg)(sender, message, a, b, c, d);

        if (message == UM_COMMAND && (a == ID_TOGGLE_ITEM_TRADE_LOCK || a == ID_SORT_ITEMS)) {
          if (this->filterWindow) {
            SetControlName(this->filterWindow->Uid(), "lock_notice");
          }
          NotifyWindowStateChange(this, static_cast<int>(a));
          this->InvalidateChildren();
        }
        return result;
      }

      void OnLBtnDownDetour(int x, int y) {
        const ControlStyle* style = FindStyle(this->Uid());
        if (style && style->layoutApplied) {
          InventoryRuntimeState* state = FindRuntimeState(this->Uid());

          // 1. Search bar clear button ('x')
          if (style->searchBar.enabled && state && state->searchEdit && !state->searchEdit->text.empty() &&
              IsPointInSearchClear(style->searchBar, x, y)) {
            state->searchEdit->SetText("");
            state->lastSearchText.clear();
            const bool stillFocused = (g_windowMgr.inputWindow == state->searchEdit);
            const std::uint32_t bgRgb = ColorRGB(stillFocused ? style->searchBar.focusBgColor : style->searchBar.bgColor);
            state->searchEdit->Background(GetRValue(bgRgb), GetGValue(bgRgb), GetBValue(bgRgb));
            state->searchEdit->Show(stillFocused ? WINDOW_VISIBLE : WINDOW_HIDDEN);
            this->scroll = 0;
            SyncFilteredScrollBar(this, *style);
            this->Invalidate();
            state->searchEdit->Invalidate();
            return;
          }

          // 2. Search bar focus
          if (style->searchBar.enabled && state && state->searchEdit && IsPointInSearchBar(style->searchBar, x, y)) {
            const std::uint32_t bgRgb = ColorRGB(style->searchBar.focusBgColor);
            state->searchEdit->Background(GetRValue(bgRgb), GetGValue(bgRgb), GetBValue(bgRgb));
            state->searchEdit->Show(WINDOW_VISIBLE);
            g_windowMgr.SetFocus(state->searchEdit);
            state->lastSearchFocused = true;
            state->searchEdit->Invalidate();
            this->Invalidate();
            return;
          }

          // Blur search bar when clicking anywhere else in the inventory
          if (state && state->searchEdit && g_windowMgr.inputWindow == state->searchEdit) {
            g_windowMgr.SetFocus(nullptr);
            state->lastSearchFocused = false;
            const std::uint32_t bgRgb = ColorRGB(style->searchBar.bgColor);
            state->searchEdit->Background(GetRValue(bgRgb), GetGValue(bgRgb), GetBValue(bgRgb));
            state->searchEdit->Show(state->searchEdit->text.empty() ? WINDOW_HIDDEN : WINDOW_VISIBLE);
            state->searchEdit->Invalidate();
            this->Invalidate();
          }

          // 3. Category grid click (switch active category & consume click)
          if (style->categoryGrid.enabled) {
            const int hitCat = CategoryIndexAt(style->categoryGrid, x, y);
            if (hitCat >= 0) {
              InventoryRuntimeState& st = GetRuntimeState(this->Uid());
              if (st.activeCategoryIndex != hitCat) {
                st.activeCategoryIndex = hitCat;
                this->scroll = 0;
                SyncFilteredScrollBar(this, *style);
                this->Invalidate();
              }
              return;
            }
          }

          if (style->hasDragBarHeight && y >= 17 && y < style->dragBarHeight) {
            this->UIFrameWnd::OnLBtnDown(x, y);
          }
        }
        (this->*g_itemOnLBtnDown)(x, y);
      }

      void OnMouseMoveDetour(int x, int y) {
        (this->*g_itemOnMouseMove)(x, y);
        // UIItemWnd inherits UIFrameWnd::OnMouseMove, so always verify runtime type via base cast!
        if (auto* inv = dynamic_cast<UIItemWnd*>(static_cast<UIWindow*>(this))) {
          const ControlStyle* style = FindStyle(inv->Uid());
          if (style && style->layoutApplied) {
            bool dirty = false;
            InventoryRuntimeState& st = GetRuntimeState(inv->Uid());

            if (style->categoryGrid.enabled) {
              const int newCat = CategoryIndexAt(style->categoryGrid, x, y);
              if (st.hoveredCategoryIndex != newCat) {
                st.hoveredCategoryIndex = newCat;
                dirty = true;
              }
            }

            if (style->itemGrid.configured && HasHoverStyling(style->itemGrid)) {
              const int newSlot = SlotIndexAt(inv, *style, x, y);
              if (st.hoveredSlot != newSlot) {
                st.hoveredSlot = newSlot;
                dirty = true;
              }
            }

            if (dirty) {
              inv->Invalidate();
            }
          }
        }
      }

      void OnProcessDetour() {
        (this->*g_itemOnProcess)();
        const ControlStyle* style = FindStyle(this->Uid());
        if (!style || !style->layoutApplied) {
          return;
        }
        InventoryRuntimeState& st = GetRuntimeState(this->Uid());
        bool dirty = false;

        // Clear hover states when cursor leaves the inventory window
        if (g_windowMgr.hoverWindow != this) {
          if (st.hoveredSlot != -1) {
            st.hoveredSlot = -1;
            dirty = true;
          }
          if (st.hoveredCategoryIndex != -1) {
            st.hoveredCategoryIndex = -1;
            dirty = true;
          }
        }

        // Poll managed search UIEditCtrl for live text & focus changes
        if (style->searchBar.enabled && st.searchEdit) {
          const bool focused = (g_windowMgr.inputWindow == st.searchEdit);
          const bool shouldShow = focused || !st.searchEdit->text.empty();
          if (st.lastSearchFocused != focused) {
            st.lastSearchFocused = focused;
            const std::uint32_t bgRgb = ColorRGB(focused ? style->searchBar.focusBgColor : style->searchBar.bgColor);
            st.searchEdit->Background(GetRValue(bgRgb), GetGValue(bgRgb), GetBValue(bgRgb));
            st.searchEdit->Show(shouldShow ? WINDOW_VISIBLE : WINDOW_HIDDEN);
            st.searchEdit->Invalidate();
            dirty = true;
          } else if ((st.searchEdit->geometry.visible != WINDOW_HIDDEN) != shouldShow) {
            st.searchEdit->Show(shouldShow ? WINDOW_VISIBLE : WINDOW_HIDDEN);
            dirty = true;
          }
          if (st.lastSearchText != st.searchEdit->text) {
            st.lastSearchText = st.searchEdit->text;
            this->scroll = 0;
            SyncFilteredScrollBar(this, *style);
            dirty = true;
          }
        }

        // Live updates for dynamic weight bar, Zeny footer, and category counters
        if (style->weightBar.configured && style->weightBar.visible) {
          if (st.lastWeight != g_session.m_weight || st.lastMaxWeight != g_session.m_maxWeight) {
            st.lastWeight = g_session.m_weight;
            st.lastMaxWeight = g_session.m_maxWeight;
            dirty = true;
          }
        }
        if (style->zenyText.configured && style->zenyText.visible) {
          if (st.lastZeny != g_session.m_zeny) {
            st.lastZeny = g_session.m_zeny;
            dirty = true;
          }
        }
        if (IsFilteredMode(*style)) {
          const std::size_t invSize = g_session.m_inventoryItems.size();
          if (st.lastInventorySize != invSize) {
            st.lastInventorySize = invSize;
            SyncFilteredScrollBar(this, *style);
            dirty = true;
          }
        }

        if (dirty) {
          this->Invalidate();
        }
      }

      void UpdateScrollBarDetour() {
        if (auto* inv = dynamic_cast<UIItemWnd*>(static_cast<UIWindow*>(this))) {
          if (const ControlStyle* style = FindStyle(inv->Uid()); style && style->layoutApplied && IsFilteredMode(*style)) {
            SyncFilteredScrollBar(inv, *style);
            return;
          }
        }
        (this->*g_itemUpdateScrollBar)();
      }
    };
  }

  void RecalculateInventoryGrid(UIItemWnd* itemWnd, const ControlStyle& style) {
    if (!itemWnd) return;
    if (IsFilteredMode(style)) {
      SyncFilteredScrollBar(itemWnd, style);
      itemWnd->Invalidate();
      return;
    }
    int originX = 40, originY = 17, cellW = 32, cellH = 32, gapX = 0, gapY = 0, iconOffX = 4, iconOffY = 4;
    int cols = 0, rows = 0;
    ComputeGridDimensions(itemWnd, style, originX, originY, cellW, cellH, gapX, gapY, iconOffX, iconOffY, cols, rows);
    itemWnd->columns = cols;
    itemWnd->visibleRows = rows;
    itemWnd->UpdateScrollBar();
    itemWnd->Invalidate();
  }

  void SyncInventorySearchControl(UIItemWnd* itemWnd, const ControlStyle& style) {
    if (!itemWnd) return;
    InventoryRuntimeState& st = GetRuntimeState(itemWnd->Uid());
    const SearchBarStyle& sb = style.searchBar;

    if (!sb.enabled) {
      if (st.searchEdit) {
        if (g_windowMgr.inputWindow == st.searchEdit) {
          g_windowMgr.SetFocus(nullptr);
        }
        st.searchEdit->Show(WINDOW_HIDDEN);
        st.searchEdit->Move(-200, -200);
        st.searchEdit->SetText("");
        st.lastSearchText.clear();
      }
      return;
    }

    const int leftPad = sb.iconPath.empty() ? 22 : (std::min(14, sb.height - 6) + 10);
    const int rightPad = sb.clearButton ? 18 : 6;
    const int editW = std::max(24, sb.width - leftPad - rightPad);
    const int editH = std::max(14, sb.height - 4);
    const int editX = sb.x + leftPad;
    const int editY = sb.y + (sb.height - editH) / 2;

    const bool focused = (st.searchEdit != nullptr && g_windowMgr.inputWindow == st.searchEdit);
    const std::uint32_t bgRgb = ColorRGB(focused ? sb.focusBgColor : sb.bgColor);

    if (!st.searchEdit) {
      auto* edit = new UIEditCtrl();
      edit->SetSize(editW, editH);
      edit->Move(editX, editY);
      edit->flat = 1;
      edit->Background(GetRValue(bgRgb), GetGValue(bgRgb), GetBValue(bgRgb));
      edit->maximum = 64;
      edit->invalidatesParent = 1;
      edit->SetText("");
      itemWnd->AddChild(edit);
      SetControlName(edit->Uid(), "search_input");
      st.searchEdit = edit;
    }

    st.searchEdit->flat = 1;
    st.searchEdit->Background(GetRValue(bgRgb), GetGValue(bgRgb), GetBValue(bgRgb));
    st.searchEdit->textColor = ColorRGB(sb.textColor);
    st.searchEdit->topPadding = std::max(0, (editH - 14) / 2);
    if (st.searchEdit->geometry.width != editW || st.searchEdit->geometry.height != editH) {
      st.searchEdit->Resize(editW, editH);
    }
    st.searchEdit->Move(editX, editY);
    const bool shouldShow = focused || !st.searchEdit->text.empty();
    st.searchEdit->Show(shouldShow ? WINDOW_VISIBLE : WINDOW_HIDDEN);
    st.searchEdit->Invalidate();
  }

  void ResetInventorySearchControl(UIItemWnd* itemWnd) {
    if (!itemWnd) return;
    if (InventoryRuntimeState* st = FindRuntimeState(itemWnd->Uid())) {
      st->activeCategoryIndex = 0;
      st->hoveredCategoryIndex = -1;
      st->hoveredSlot = -1;
      if (st->searchEdit) {
        if (g_windowMgr.inputWindow == st->searchEdit) {
          g_windowMgr.SetFocus(nullptr);
        }
        st->searchEdit->Show(WINDOW_HIDDEN);
        st->searchEdit->Move(-200, -200);
        st->searchEdit->SetText("");
        st->lastSearchText.clear();
      }
    }
  }

  void ClearInventoryHoverState(std::uint32_t uid) {
    g_runtimeByUid.erase(uid);
  }

  void ClearAllInventoryHoverState() {
    g_runtimeByUid.clear();
  }

  bool InstallInventoryHooks(const RoHostApi* host) {
    return ro::HookVirtual<&UIItemWnd::Paint>(host, &ItemWndHook::PaintDetour, g_itemPaint, kName) &&
           ro::HookVirtual<&UIItemWnd::SendMsg>(host, &ItemWndHook::SendMsgDetour, g_itemSendMsg, kName) &&
           ro::Hook(host, &UIItemWnd::GetItemAt, &ItemWndHook::GetItemAtDetour, g_itemGetItemAt, kName) &&
           ro::HookVirtual<&UIItemWnd::OnLBtnDown>(host, &ItemWndHook::OnLBtnDownDetour, g_itemOnLBtnDown, kName) &&
           ro::HookVirtual<&UIItemWnd::OnMouseMove>(host, &ItemWndHook::OnMouseMoveDetour, g_itemOnMouseMove, kName) &&
           ro::HookVirtual<&UIItemWnd::OnProcess>(host, &ItemWndHook::OnProcessDetour, g_itemOnProcess, kName) &&
           ro::Hook(host, &UIItemBaseWnd::UpdateScrollBar, &ItemWndHook::UpdateScrollBarDetour, g_itemUpdateScrollBar,
                    kName);
  }
}
