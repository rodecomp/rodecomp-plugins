#include "LuaUI.h"

#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Items/UIItemWnd.h"
#include "UI/Lists/UIScrollBar.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIResizer.h"
#include "UI/Window/UIWindow.h"
#include "UI/Window/UIWindowMgr.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <typeinfo>
#include <unordered_map>
#include <vector>

namespace luaui {
  namespace {
    std::unordered_map<int, std::string> g_idToFolder;
    std::unordered_map<std::string, int> g_folderToId;
    std::unordered_map<std::uint32_t, std::string> g_controlNames;
    std::unordered_map<std::uint32_t, ControlStyle> g_styles;
    std::unordered_map<std::uint32_t, DefaultWindowSnapshot> g_snapshots;

    std::string ToLowerAscii(const std::string& input) {
      std::string out = input;
      for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
          ch = static_cast<char>(ch - 'A' + 'a');
        }
      }
      return out;
    }

    bool IsRetired(UIWindow* window) {
      if (!window) return true;
      const auto& retired = g_windowMgr.retired;
      return std::find(retired.begin(), retired.end(), window) != retired.end();
    }

    UIWindow* SearchSubtreeByUid(UIWindow* node, std::uint32_t uid) {
      if (!node) return nullptr;
      if (node->Uid() == uid) return node;
      for (UIWindow* child : node->m_children) {
        if (UIWindow* found = SearchSubtreeByUid(child, uid)) {
          return found;
        }
      }
      return nullptr;
    }

    void EraseRecursive(UIWindow* node) {
      if (!node) return;
      const std::uint32_t uid = node->Uid();
      g_styles.erase(uid);
      g_controlNames.erase(uid);
      g_snapshots.erase(uid);
      ClearInventoryHoverState(uid);
      OnLuaWindowDestroyed(uid);
      for (UIWindow* child : node->m_children) {
        EraseRecursive(child);
      }
    }

    void CaptureChildSnapshots(UIWindow* node, std::vector<DefaultChildSnapshot>& out) {
      if (!node) return;
      for (UIWindow* child : node->m_children) {
        if (!child) continue;
        DefaultChildSnapshot snap;
        snap.uid = child->Uid();
        snap.x = child->geometry.x;
        snap.y = child->geometry.y;
        snap.width = child->geometry.width;
        snap.height = child->geometry.height;
        snap.visible = child->geometry.visible;
        snap.targetAlpha = child->geometry.targetAlpha;
        if (auto* tab = dynamic_cast<UITabControl*>(child)) {
          snap.isTabControl = true;
          snap.tabLayout = tab->layout;
          snap.tabHeight = tab->tabHeight;
          snap.tabLabels = tab->labels;
        }
        out.push_back(snap);
        CaptureChildSnapshots(child, out);
      }
    }
  }

  void InitDefaultWindowMappings() {
    g_idToFolder.clear();
    g_folderToId.clear();

    const std::pair<int, const char*> defaults[] = {
      {WID_BASICINFOWND, "basicinfo"},
      {WID_CHATWND, "chat"},
      {WID_LOGINWND, "login"},
      {WID_ITEMWND, "inventory"},
      {WID_TOOLTIPWND, "tooltip"},
      {WID_EQUIPWND, "equipment"},
      {WID_STATUSWND, "status"},
      {WID_ITEMCOLLECTIONWND, "iteminfo"},
      {WID_OPTIONWND, "option"},
      {WID_MINIMAPZOOMWND, "minimapzoom"},
      {WID_ITEMDROPCNTWND, "itemdrop"},
      {WID_SAYDIALOGWND, "npcdialog"},
      {WID_CHOOSEWND, "npcselect"},
      {WID_MENUWND, "menu"},
      {WID_ITEMSHOPWND, "shop"},
      {WID_EXCHANGEWND, "trade"},
      {WID_ITEMSTOREWND, "storage"},
      {WID_MESSENGERGROUPWND, "friends"},
      {WID_SHORTCUTWND, "shortcut"},
      {WID_SKILLLISTWND, "skill"},
      {WID_GUILDWND, "guild"},
      {WID_EMOTIONWND, "emotion"},
      {WID_PETINFOWND, "pet"},
      {WID_HOMUNINFOWND, "homunculus"},
      {WID_MERINFOWND, "mercenary"},
      {WID_ROMAPWND, "worldmap"},
      {WID_ESCOPTIONWND, "escoption"},
      {WID_HOTKEYWND, "hotkey"},
      {WID_QUIKSLOTWND, "quickslot"},
      {WID_NAVIGATIONV4WND, "navigation"},
      {WID_QUESTDISPLAY, "questdisplay"},
      {WID_RODEXINBOXWND, "rodex"},
      {WID_ACHIEVEMENTWND, "achievement"},
      {WID_MINIMAPWND, "minimap"},
      {WID_BANK_NEWWND, "bank"},
      {WID_ROUNDBOXTOOLTIPWND, "roundtooltip"},
      {WID_NEWSELECTCHARWND, "charselect"},
      {WID_STYLINGSHOPWND, "stylingshop"},
      {WID_REFININGWND, "refining"},
      {WID_SWAPEQUIPMENTWND, "swapequipment"},
      {WID_MENUICONWND, "menuicon"},
      {WID_CASHSHOP_WND, "cashshop"},
      {WID_RENEWQUESTWND, "quest"},
      {WID_BARTERMARKETWND, "barter"},
      {WID_GRADEENCHANTWND, "gradeenchant"},
      {WID_REPUTEWND, "repute"},
      {WID_RUNESYSTEMWND, "runesystem"},
      {WID_ENCHANTUI, "enchant"},
      {WID_GAMESETTINGSUI, "gamesettings"},
    };

    for (const auto& [wid, folder] : defaults) {
      RegisterWindowFolder(wid, folder);
    }
  }

  void RegisterWindowFolder(int windowId, const std::string& folder) {
    const std::string normalized = ToLowerAscii(folder);
    g_idToFolder[windowId] = normalized;
    g_folderToId[normalized] = windowId;
  }

  std::string FolderForWindowId(int windowId) {
    if (auto it = g_idToFolder.find(windowId); it != g_idToFolder.end()) {
      return it->second;
    }
    return {};
  }

  int WindowIdForFolder(const std::string& folder) {
    const std::string normalized = ToLowerAscii(folder);
    if (auto it = g_folderToId.find(normalized); it != g_folderToId.end()) {
      return it->second;
    }
    return -1;
  }

  UIWindow* LookupWindowById(int windowId) {
    UIWindow* window = g_windowMgr.LookupWindow(static_cast<WindowId>(windowId));
    if (!window) {
      for (UIWindow* candidate : g_windowMgr.rendered) {
        if (candidate && candidate->geometry.id == windowId && !IsRetired(candidate)) {
          return candidate;
        }
      }
      for (const auto& [key, overlay] : g_windowMgr.overlays) {
        if (overlay && overlay->geometry.id == windowId && !IsRetired(overlay)) {
          return overlay;
        }
      }
      return nullptr;
    }
    if (IsRetired(window)) {
      return nullptr;
    }
    // Verify the window is actively managed (prevents stale pointers left by the game after close)
    const auto& rendered = g_windowMgr.rendered;
    if (std::find(rendered.begin(), rendered.end(), window) != rendered.end()) {
      return window;
    }
    for (const auto& [key, overlay] : g_windowMgr.overlays) {
      if (overlay == window) return window;
    }
    const auto& excluded = g_windowMgr.snapExcluded;
    if (std::find(excluded.begin(), excluded.end(), window) != excluded.end()) {
      return window;
    }
    return nullptr;
  }

  UIWindow* FindLiveWindowByUid(std::uint32_t uid) {
    if (uid == 0xFFFFFFFFu) {
      return nullptr;
    }
    for (UIWindow* root : g_windowMgr.rendered) {
      if (!root || IsRetired(root)) continue;
      if (UIWindow* found = SearchSubtreeByUid(root, uid)) {
        return found;
      }
    }
    for (const auto& [key, overlay] : g_windowMgr.overlays) {
      if (!overlay || IsRetired(overlay)) continue;
      if (UIWindow* found = SearchSubtreeByUid(overlay, uid)) {
        return found;
      }
    }
    for (UIWindow* root : g_windowMgr.snapExcluded) {
      if (!root || IsRetired(root)) continue;
      if (UIWindow* found = SearchSubtreeByUid(root, uid)) {
        return found;
      }
    }
    return nullptr;
  }

  void RegisterKnownControlNames(UIWindow* root) {
    if (!root) return;

    // UIItemWnd (Inventory): give every control a stable semantic name without touching geometry.id
    if (auto* inv = dynamic_cast<UIItemWnd*>(root)) {
      SetControlName(inv->Uid(), "inventory");
      if (inv->resizer) SetControlName(inv->resizer->Uid(), "resizer");
      if (inv->scrollBar) SetControlName(inv->scrollBar->Uid(), "scrollbar");
      if (inv->titleButtons[0]) SetControlName(inv->titleButtons[0]->Uid(), "btn_base");
      if (inv->titleButtons[1]) SetControlName(inv->titleButtons[1]->Uid(), "btn_minimize");
      if (inv->titleButtons[2]) SetControlName(inv->titleButtons[2]->Uid(), "btn_close");
      if (inv->tabs) SetControlName(inv->tabs->Uid(), "tabs");
      if (inv->lockDropBox) SetControlName(inv->lockDropBox->Uid(), "chk_lock_drop");
      if (inv->optionBox) SetControlName(inv->optionBox->Uid(), "chk_item_compare");
      if (inv->countButton) SetControlName(inv->countButton->Uid(), "btn_extend");
      if (inv->dealLockButton) SetControlName(inv->dealLockButton->Uid(), "btn_trade_lock");
      if (inv->filterButton) SetControlName(inv->filterButton->Uid(), "btn_sort");
      if (inv->filterWindow) SetControlName(inv->filterWindow->Uid(), "lock_notice");
      return;
    }

    // Generic semantic names for common standard controls on ANY window (by ID & type)
    int scrollbarIdx = 0;
    int tabIdx = 0;
    int resizerIdx = 0;
    for (UIWindow* child : root->m_children) {
      if (!child) continue;
      if (g_controlNames.find(child->Uid()) != g_controlNames.end()) continue;
      switch (child->geometry.id) {
      case ID_BASE: SetControlName(child->Uid(), "btn_base"); continue;
      case ID_CLOSE: SetControlName(child->Uid(), "btn_close"); continue;
      case ID_MINI: SetControlName(child->Uid(), "btn_minimize"); continue;
      case ID_OK: SetControlName(child->Uid(), "btn_ok"); continue;
      case ID_CANCEL: SetControlName(child->Uid(), "btn_cancel"); continue;
      default: break;
      }
      if (dynamic_cast<UIResizer*>(child)) {
        SetControlName(child->Uid(), resizerIdx == 0 ? "resizer" : "resizer_" + std::to_string(resizerIdx));
        ++resizerIdx;
      } else if (dynamic_cast<UIScrollBar*>(child)) {
        SetControlName(child->Uid(), scrollbarIdx == 0 ? "scrollbar" : "scrollbar_" + std::to_string(scrollbarIdx));
        ++scrollbarIdx;
      } else if (dynamic_cast<UITabControl*>(child)) {
        SetControlName(child->Uid(), tabIdx == 0 ? "tabs" : "tabs_" + std::to_string(tabIdx));
        ++tabIdx;
      }
    }
  }

  void SetControlName(std::uint32_t uid, const std::string& name) {
    if (name.empty()) {
      g_controlNames.erase(uid);
    } else {
      g_controlNames[uid] = name;
    }
  }

  std::string GetControlName(std::uint32_t uid) {
    if (auto it = g_controlNames.find(uid); it != g_controlNames.end()) {
      return it->second;
    }
    return {};
  }

  std::string GetCleanTypeName(UIWindow* window) {
    if (!window) return "nil";
    const char* raw = typeid(*window).name();
    if (!raw) return "UIWindow";
    if (std::strncmp(raw, "class ", 6) == 0) {
      return raw + 6;
    }
    if (std::strncmp(raw, "struct ", 7) == 0) {
      return raw + 7;
    }
    return raw;
  }

  UIWindow* FindChildById(UIWindow* root, int id) {
    if (!root) return nullptr;
    for (UIWindow* child : root->m_children) {
      if (!child) continue;
      if (child->geometry.id == id) {
        return child;
      }
      if (UIWindow* nested = FindChildById(child, id)) {
        return nested;
      }
    }
    return nullptr;
  }

  UIWindow* FindChildByName(UIWindow* root, const std::string& name) {
    if (!root || name.empty()) return nullptr;
    const std::string target = ToLowerAscii(name);
    for (UIWindow* child : root->m_children) {
      if (!child) continue;
      if (auto it = g_controlNames.find(child->Uid()); it != g_controlNames.end()) {
        if (ToLowerAscii(it->second) == target) {
          return child;
        }
      }
      if (UIWindow* nested = FindChildByName(child, name)) {
        return nested;
      }
    }
    return nullptr;
  }

  void CollectChildrenByType(UIWindow* root, const std::string& typeName, std::vector<UIWindow*>& out) {
    if (!root || typeName.empty()) return;
    const std::string target = ToLowerAscii(typeName);
    for (UIWindow* child : root->m_children) {
      if (!child) continue;
      if (ToLowerAscii(GetCleanTypeName(child)) == target) {
        out.push_back(child);
      }
      CollectChildrenByType(child, typeName, out);
    }
  }

  void DumpWindowTree(UIWindow* root, int depth) {
    if (!root) return;
    std::string indent(static_cast<std::size_t>(depth) * 2, ' ');
    const std::string name = GetControlName(root->Uid());
    const std::string type = GetCleanTypeName(root);
    LogInfo("%s[%s] name='%s' id=%d uid=%u pos=(%d,%d) size=%dx%d vis=%d", indent.c_str(), type.c_str(),
            name.c_str(), root->geometry.id, root->Uid(), root->geometry.x, root->geometry.y, root->geometry.width,
            root->geometry.height, root->geometry.visible);
    for (UIWindow* child : root->m_children) {
      DumpWindowTree(child, depth + 1);
    }
  }

  ControlStyle* FindStyle(std::uint32_t uid) {
    auto it = g_styles.find(uid);
    return it != g_styles.end() ? &it->second : nullptr;
  }

  ControlStyle& GetOrCreateStyle(std::uint32_t uid) {
    ControlStyle& style = g_styles[uid];
    style.active = true;
    return style;
  }

  void ClearWindowStylesRecursive(UIWindow* root) {
    if (!root) return;
    g_styles.erase(root->Uid());
    for (UIWindow* child : root->m_children) {
      ClearWindowStylesRecursive(child);
    }
  }

  void CaptureSnapshotIfNeeded(UIWindow* root, int windowId) {
    if (!root) return;
    const std::uint32_t uid = root->Uid();
    if (g_snapshots.find(uid) != g_snapshots.end()) {
      return;
    }
    DefaultWindowSnapshot snap;
    snap.uid = uid;
    snap.windowId = windowId;
    snap.x = root->geometry.x;
    snap.y = root->geometry.y;
    snap.width = root->geometry.width;
    snap.height = root->geometry.height;
    snap.visible = root->geometry.visible;
    snap.targetAlpha = root->geometry.targetAlpha;
    CaptureChildSnapshots(root, snap.children);
    g_snapshots.emplace(uid, std::move(snap));
  }

  void RestoreSnapshot(UIWindow* root) {
    if (!root) return;
    auto it = g_snapshots.find(root->Uid());
    if (it == g_snapshots.end()) {
      return;
    }
    const DefaultWindowSnapshot& snap = it->second;
    if (root->geometry.width != snap.width || root->geometry.height != snap.height) {
      root->Resize(snap.width, snap.height);
    }
    root->Move(snap.x, snap.y);
    root->Show(snap.visible);
    root->geometry.targetAlpha = snap.targetAlpha;
    root->geometry.currentAlpha = snap.targetAlpha;

    if (auto* inv = dynamic_cast<UIItemWnd*>(root)) {
      ResetInventorySearchControl(inv);
      inv->expandedHeight = snap.height;
      inv->columns = (snap.width - 40) / 32;
      inv->visibleRows = (snap.height - 38) / 32;
      inv->UpdateScrollBar();
    }

    for (const DefaultChildSnapshot& childSnap : snap.children) {
      if (UIWindow* child = SearchSubtreeByUid(root, childSnap.uid)) {
        if (child->geometry.width != childSnap.width || child->geometry.height != childSnap.height) {
          child->Resize(childSnap.width, childSnap.height);
        }
        child->Move(childSnap.x, childSnap.y);
        child->Show(childSnap.visible);
        child->geometry.targetAlpha = childSnap.targetAlpha;
        child->geometry.currentAlpha = childSnap.targetAlpha;
        if (childSnap.isTabControl) {
          if (auto* tab = dynamic_cast<UITabControl*>(child)) {
            tab->layout = childSnap.tabLayout;
            tab->tabHeight = childSnap.tabHeight;
            if (!childSnap.tabLabels.empty() && childSnap.tabLabels.size() == tab->labels.size()) {
              tab->labels = childSnap.tabLabels;
            }
            tab->RecalculateWidths();
            tab->FitToTabs();
          }
        }
      }
    }
    root->InvalidateChildren();
  }

  void OnWindowDestroyed(UIWindow* window) {
    EraseRecursive(window);
  }

  void OnAllWindowsReset() {
    g_styles.clear();
    g_controlNames.clear();
    g_snapshots.clear();
    ClearAllInventoryHoverState();
    OnLuaWindowsReset();
  }
}
