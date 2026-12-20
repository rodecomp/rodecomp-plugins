# LuaUI — Lua-Driven Visual UI Customization

The **`LuaUI`** plugin (`Plugins/Interface/LuaUI/`) adds a visual customization layer powered by **Lua 5.1.4** and **external images** (`BMP`, `PNG`, `TGA`, `JPG`) for any Ragnarok Online (`rodecomp`) client interface, while keeping **100% of the original C++ game logic intact** (networking, events, drag-and-drop, inventory, equipment, skills, chat, clicks, and window lifecycles).

---

## 1. Architecture and Loading Priority

Whenever a game window is created or opened (`UIWindowMgr::EnsureWindow` or `UIWindowMgr::CreateLayoutWindow`):

1. The client builds the window and all of its child controls using its original C++ implementation.
2. `LuaUI` registers semantic names for controls without mutating any original `geometry.id` (preserving full compatibility with `SendMsg` / `UM_COMMAND`).
3. The plugin captures a snapshot of the original window and child states (used for clean rollback on script error or removal).
4. The plugin looks for `data/Interface/<folder>/layout.lua`:
   - **Priority 1:** Loose external file on disk (`data/Interface/...`).
   - **Priority 2:** File packed inside registered GRF archives (`PakRegistry`).
5. If found, the script executes in an isolated per-window Lua environment and invokes `OnApply(window)`.
6. If **not found**, the interface behaves identically to the vanilla client.
7. If a **syntax or runtime error** occurs in Lua, the error message and stack trace are written to `RoPluginHost.log`, the window is cleanly restored to its default snapshot, and the client keeps running without crashing.

### Image Resolution Priority
Any image path passed from Lua (e.g. `"Interface/inventory/images/background.bmp"`) is resolved in this order:
1. `data/<path>` (disk)
2. `data/Interface/<path>` (disk)
3. `data/texture/<path>` (disk)
4. The same paths inside registered GRFs (`PakRegistry`)
5. Fallback to `ResourceMgr::Instance().Load(Resolve(path))` (supports native client paths like `"유저인터페이스\\..."` and active skins).

---

## 2. Folder Structure

Copy the template folder `Plugins/Interface/LuaUI/data/Interface/` to `<client_dir>/data/Interface/`:

```text
data/
└── Interface/
    ├── core/
    │   ├── api.lua          -- High-level extensions on the global UI.* table
    │   ├── constants.lua    -- Semantic control names and helper constants
    │   └── helpers.lua      -- Anchoring, placement, and safe image fallback helpers
    │
    ├── common/
    │   ├── buttons.lua      -- Reusable button skinning helpers
    │   ├── fonts.lua        -- Font presets
    │   └── themes.lua       -- Shared themes (e.g. DarkObsidian, ClassicParchment)
    │
    ├── inventory/
    │   ├── layout.lua       -- Full Inventory (WID_ITEMWND) reference layout
    │   └── images/          -- External Inventory images (.bmp/.png/.tga/.jpg)
    │
    ├── equipment/           -- layout.lua.example (inactive until renamed to layout.lua)
    ├── status/
    ├── skill/
    ├── chat/
    ├── minimap/
    ├── basicinfo/
    ├── shortcut/
    └── option/
```

Shared modules in `core/` and `common/` can be imported with `require("common.themes")`, `require("core.helpers")`, etc.

---

## 3. Live Hot Reload

Reload edited Lua scripts and external images on disk without restarting the game:

- **In-game chat:**
  - `/reloadui` — reloads all open windows, `require` modules, and the image cache.
  - `/reloadui inventory` — reloads only the Inventory layout.
- **From Lua:**
  - `UI.ReloadLayout("inventory")`
  - `UI.ReloadLayout()` (reloads all open windows)

Reloading clears the image and `require` caches, restores the default snapshot, and re-runs `OnApply(window)` on the existing controls **without recreating widgets or losing items, active tab, or scroll position**.

---

## 4. Supported Callbacks in `layout.lua`

Each `<folder>/layout.lua` runs in its own isolated environment (no global name collisions across windows):

```lua
function OnApply(window)
  -- Called when the window opens and on every /reloadui
end

function OnResize(window, width, height)
  -- Optional: called when the user resizes the window (e.g. Inventory)
end

function OnStateChange(window, commandId)
  -- Optional: called on window state changes (e.g. ID_TOGGLE_ITEM_TRADE_LOCK, ID_SORT_ITEMS, ID_MINI)
end
```

---

## 5. Lua API Reference

### 5.1 Global `UI` Table

| Function | Description |
| --- | --- |
| `UI.GetWindow(widOrName)` | Returns a handle to an open window by `WID_*` (integer) or folder name (e.g. `"inventory"`), or `nil`. |
| `UI.GetOpenWindows()` | Returns a list of all currently open top-level windows. |
| `UI.RegisterWindow(wid, folder)` | Registers any additional `WindowId` to load `data/Interface/<folder>/layout.lua`. |
| `UI.ReloadLayout([folder])` | Hot-reloads layout scripts, `require` modules, and the image cache. |
| `UI.ClearImageCache()` | Clears the external image cache. |
| `UI.GetScreenSize()` | Returns `width, height` of the game viewport. |
| `UI.GetWeight()` | Returns `weight, maxWeight, percent` for the local character from `CSession`. |
| `UI.GetZeny()` | Returns the local character's current Zeny from `CSession`. |
| `UI.ImageExists(path)` | Returns `true` if the image exists on disk (`data/`) or in a GRF. |
| `UI.FileExists(path)` | Returns `true` if the file exists on disk (`data/`) or in a GRF. |
| `UI.Log(msg)` | Writes a message to `RoPluginHost.log`. |
| `UI.ChatPrint(msg [, color])` | Prints a local message to the client chat window. |
| `UI.RGB(r, g, b)` | Packs RGB (0–255) into a native `COLORREF`. |
| `UI.RGBA(r, g, b, a)` | Packs RGBA (0–255). |
| `UI.Hex("#RRGGBB")` | Parses a hex color string (`"#RRGGBB"` or `"#RRGGBBAA"`) into a native color. |
| `UI.Inspect(widOrName)` | (via `core/api.lua`) Dumps the window's entire control tree to `RoPluginHost.log`. |

### 5.2 Control Identification & Hierarchy (`window` / `control`)

All handles are backed by runtime `UID`s rather than raw pointers. If a window is destroyed, `handle:IsValid()` safely returns `false` with no risk of dangling pointer crashes.

- `w:IsValid()` → `boolean`
- `w:GetId()` → `integer` (`geometry.id`)
- `w:GetUid()` → `integer` (unique runtime object ID)
- `w:GetName()` / `w:SetName(name)` → semantic name (does not change `geometry.id`)
- `w:GetType()` → C++ class name (e.g. `"UIItemWnd"`, `"UIBitmapButton"`, `"UICheckBox"`, `"UIScrollBar"`, `"UITabControl"`, `"UIResizer"`, `"UIStaticText"`, `"UIEditCtrl"`, `"UIListBox"`)
- `w:GetParent()` / `w:GetChildren()`
- `w:FindChild(idOrName)` — recursive lookup by integer `UIID` (`ID_SORT_ITEMS`) or semantic name (`"tabs"`, `"scrollbar"`, `"resizer"`)
- `w:FindChildById(id)` / `w:FindChildByName(name)`
- `w:FindChildrenByType(typeName)` — returns all descendants matching a C++ type name
- `w:DumpTree()` — logs the full hierarchy (type, name, ID, position, size, visibility) to `RoPluginHost.log`

### 5.3 Geometry, Visibility, and Opacity

- `w:Move(x, y)` / `w:SetPosition(x, y)` / `w:GetPosition()` → `x, y`
- `w:SetSize(w, h)` / `w:Resize(w, h)` / `w:GetSize()` → `w, h`
- `w:SetBounds(x, y, w, h)` / `w:GetBounds()` → `x, y, w, h`
- `w:Show()` / `w:Hide()` / `w:SetVisible(bool)` / `w:IsVisible()`
- `w:SetEnabled(bool)`
- `w:SetAlpha(0..255)` / `w:GetAlpha()` / `w:SetOpacity(0.0..1.0)`
- `w:SetSizeConstraints(minW, minH [, maxW, maxH])`
- `w:Invalidate()` / `w:ResetStyle()`

### 5.4 Backgrounds, Borders, Title Bar, and Decorations

All fill and border color arguments support full alpha blending via `"#RRGGBBAA"`, `UI.RGBA(r, g, b, a)`, or `{ r, g, b, a }` (6-digit `"#RRGGBB"` and `UI.RGB(r, g, b)` automatically pack opaque alpha `0xFF`).

- `w:SetBackground(path [, opts])`
  - `opts`: `{ mode = "stretch" | "direct" | "tile" | "nineslice" | "cover" | "contain", opacity = 1.0, tint = "#RRGGBBAA", slice = { left, top, right, bottom }, transparent = false, replacePaint = true }`
  - `"cover"` fills the window preserving aspect ratio with centered cropping; `"contain"` fits the entire image preserving aspect ratio.
- `w:ClearBackground()`
- `w:SetBackgroundColor(color)` (accepts `"#RRGGBB"`, `"#RRGGBBAA"`, `r, g, b`, `{r, g, b [, a]}`, `UI.RGB(...)`, or `UI.RGBA(...)`)
- `w:SetBorder(color [, thickness [, rounded [, innerOpts]]])` or `w:SetBorder({ color, thickness, rounded, radius, innerColor, innerThickness })`
  - Supports translucent borders, configurable corner `radius` (anti-aliased rounded window frame), and an optional inner border (`innerColor` / `innerBorderColor`, `innerThickness` / `innerBorderThickness`).
- `w:SetTitleBarVisible(bool)` / `w:SetBottomBarVisible(bool)`
- `w:SetTitleText(text [, opts])` — `opts`: `{ x, y, color, fontFamily, fontSize, bold }`
- `w:SetDragBarHeight(height)` — sets the draggable header height of the window
- `w:SetDecorImage(name, path, x, y [, w, h [, transparent]])`
- `w:SetDecorRect(name, x, y, w, h, color [, borderColor [, borderThickness [, radius]]])` — supports alpha blending on both fill and border plus optional rounded corners (`radius`)
- `w:SetDecorText(name, text, x, y [, opts])` — `opts`: `{ color, outlineColor, fontFamily, fontSize, bold, italic, align, width }`
- `w:RemoveDecor(name)` / `w:ClearDecor()`

### 5.5 Buttons, Checkboxes, and Static Images

- `btn:SetBitmap(path [, state [, resizeToImage]])` (`state`: `BTN_NORMAL`, `BTN_HOVER`, `BTN_PRESSED`, `BTN_DISABLED`)
- `btn:SetBitmaps(normal, hover, pressed [, disabled [, resizeToImage]])`
- `btn:SetNormalBitmap(path)` / `SetHoverBitmap(path)` / `SetPressedBitmap(path)` / `SetDisabledBitmap(path)`
- `btn:SetScaleBitmap(bool [, transparent])` — scales both custom and native RO bitmaps to fit the control's size
- `chk:SetCheckBitmaps(checkedPath, uncheckedPath [, resizeToImage])` / `chk:IsChecked()`

### 5.6 Text, Fonts, Tooltips, Tabs, Scrollbars, Lists, and Progress Bars

- `ctrl:SetText(text)` / `ctrl:GetText()`
- `ctrl:SetFont(family, size [, bold [, italic]])`
- `ctrl:SetTextColor(color)` / `ctrl:SetOutlineColor(color)`
- `ctrl:SetTooltip(text)`
- `tabs:SetTabColors({ activeFill, inactiveFill, activeBorder, inactiveBorder, activeText, inactiveText, skipFill, keepPerTabColors })`
- `tabs:SetTabLayout("horizontal" | "vertical" | "top" | "bottom" | "left" | "right")`
- `tabs:SetTabMode("text" | "icon" | "both")`
- `tabs:SetTabTextDirection("auto" | "horizontal" | "vertical" | "sideways" | "rotate270")`
  - `"auto"`: horizontal text in horizontal tabs; stacked vertical (`U/s/e`) in vertical tabs (unless `horizontalTextInVertical = true`)
  - `"horizontal"`: normal left-to-right text in any layout
  - `"vertical"` (`"stacked"`): classic RO letter-by-letter vertical stacking
  - `"sideways"` (`"rotate90"`): rotated 90° counter-clockwise (reading bottom-to-top)
  - `"rotate270"` (`"sideways_down"`): rotated 90° clockwise (reading top-to-bottom)
- `tabs:SetTabTexts({ "Use", "Equip", "Etc", "Fav" })` / `tabs:SetTabText(index0, label)`
- `tabs:SetTabSize(tabWidth, tabHeight)` / `tabs:SetTabSpacing(gap)`
- `tabs:SetTabIconSize(iconWidth [, iconHeight])`
- `tabs:SetTabIcons({ { normal = "...", active = "..." }, ... })` / `tabs:SetTabIcon(index0, normal [, active])`
- `tabs:SetTabStyle({ layout, mode, textDirection, texts, tabWidth, tabHeight, iconWidth, iconHeight, iconGap, spacing, fontSize, bold, horizontalTextInVertical, icons, colors })`
- `tabs:SetTabHeight(h)` / `tabs:SetTabPadding(p)` / `tabs:SetTabFontSize(size)` / `tabs:GetTabCount()` / `tabs:GetActiveTab()`
- `sb:SetScrollColors({ track, thumb, arrow, border })`
- `sb:SetScrollBitmaps({ track, thumb, up, down })`
- `sb:SetScrollThickness(px)`
- `list:SetSelectionColor(color)` / `list:SetLineHeight(px)`
- `bar:SetFillColor(color)` / `bar:SetBarBitmaps(fillPath [, bgPath])`

### 5.7 Item Grid, Categories, Live Search, Footer, and Item Visuals (Inventory `UIItemWnd`)

- `inventory:SetItemGrid(opts)`:
  - `x`, `y`: slot grid origin (default `40, 17`)
  - `cellWidth`, `cellHeight`: size of each slot cell (default `32, 32`)
  - `gapX`, `gapY`: horizontal and vertical spacing between slots (default `0, 0`)
  - `slotRadius`: rounded corner radius for slots, hover, and selection (default `0`)
  - `iconOffsetX`, `iconOffsetY`: offset of the item icon inside each slot (default `4, 4`)
  - `rightMargin`, `bottomMargin`: margins used to auto-calculate columns/rows on resize
  - `columns`, `rows`: optional fixed grid dimensions (omit for automatic calculation)
  - `slotBitmap`, `lockedSlotBitmap`, `selectedBitmap`, `hoverBitmap`: external slot/state images
  - `slotColor`, `slotBorderColor`, `slotBorderThickness`: translucent/solid vector slot styling
  - `hoverColor`, `hoverBorderColor`: highlight rendered on the slot under the mouse cursor
  - `selectedColor`, `selectedBorderColor`: color alternative to `selectedBitmap`
  - `panelBgColor`, `panelBorderColor`, `panelRadius`, `panelPadding`: optional outer panel drawn behind the entire slot grid
  - **Note:** `UIItemWnd::GetItemAt`, `UpdateScrollBar`, and hover tracking share the exact same filtered item list and `(cellWidth + gapX, cellHeight + gapY)` stride, keeping hover, tooltips, clicks, scrollbar, and drag-and-drop 100% synchronized.
- `inventory:SetItemVisual(opts)`:
  - `iconSize`: scaled icon size in pixels (default `24`, range `8..128`)
  - `shadowType`: `"none" | "drop"` (offset icon silhouette ignoring magenta `0xFF00FF` and alpha 0) `| "ellipse"` (soft oval shadow below the icon)
  - `shadowColor`, `shadowOffsetX`, `shadowOffsetY`, `shadowBlur` (`0` = sharp, `1..2` = cached soft box blur)
  - `showQuantity`, `qtyOffsetX`, `qtyOffsetY`, `qtyFontFamily`, `qtyFontSize`, `qtyBold`, `qtyColor`, `qtyOutline`, `qtyOutlineColor`, `qtyAlign` (`"left" | "center" | "right"`)
  - `damagedTint`: optional translucent tint applied over broken items (`it->damaged`)
  - `unidentifiedTint`: optional translucent tint applied over unidentified items (`!it->identified`)
  - `cardSlots`: `{ enabled, emptyColor, filledColor, borderColor, size, gap, offsetX, offsetY }` — draws equipment card slot indicators (filled vs empty)
  - `unidentifiedBadge`: `{ enabled, text, bgColor, borderColor, textColor, offsetX, offsetY }` — draws a `[?]` pill badge on unidentified items
  - `refineBadge`: `{ enabled, color, outlineColor, fontSize, offsetX, offsetY }` — draws `+N` on refined equipment
- `inventory:SetCategoryGrid(opts)`:
  - Replaces or augments the native 4-tab bar with a clickable multi-column category grid with live per-category item counts.
  - `enabled`, `x`, `y`, `width`, `columns`, `rowHeight`, `gapX`, `gapY`, `radius`, `hideNativeTabs`, `showCount`, `iconSize`, `fontSize`, `bold`
  - Colors: `bgColor`, `activeBgColor`, `hoverBgColor`, `borderColor`, `activeBorderColor`, `textColor`, `activeTextColor`, `countColor`, `activeCountColor`
  - `categories`: array of `{ id, label, filter, icon, activeIcon }`
  - Built-in filters: `"all"`, `"healing"`, `"usable"`, `"equip"`, `"weapon"`, `"armor"`, `"card"`, `"ammo"`, `"costume"`, `"shadow"`, `"pet"`, `"etc"`, `"favorite"`
- `inventory:SetSearchBar(opts)`:
  - Embeds a managed native `UIEditCtrl` inside a styled rounded search pill for real-time filtering by item name (case-insensitive) or numeric item ID.
  - `enabled`, `x`, `y`, `width`, `height`, `radius`, `placeholder`, `icon`, `fontSize`, `clearButton`
  - Colors: `bgColor`, `focusBgColor`, `borderColor`, `focusBorderColor`, `textColor`, `placeholderColor`
- `inventory:SetWeightBar(opts)`:
  - Automatically renders the character's live weight, status label (`NORMAL` / `50%+` / `90%+`), and rounded progress bar inside the window.
  - `visible`, `x`, `y`, `width`, `height`, `icon`, `showText`, `showStatus`, `statusLabels = { normal, warn50, warn90 }`, `thousandsSeparator`
  - `barX`, `barY`, `barWidth`, `barHeight`, `barRadius`, `trackColor`, `normalColor`, `warn50Color`, `warn90Color`, `textColor`, `statusColor`, `fontSize`, `bold`
- `inventory:SetZenyText(opts)`:
  - Automatically renders the character's formatted live Zeny balance.
  - `visible`, `x`, `y`, `width`, `align` (`"left" | "right"`), `icon`, `iconSize`, `iconGap`, `color`, `fontSize`, `bold`, `thousandsSeparator`
- `inventory:SetItemCountText(opts)`:
  - `visible`, `x`, `y`, `fontFamily`, `fontSize`, `bold`, `color`, `maxColor`, `fullColor`

---

## 6. Inventory Controls (`WID_ITEMWND`)

All native `UIItemWnd` child controls can be looked up by integer `UIID` or semantic name:

| Control | ID (`UIEnums.h`) | Semantic Name | C++ Type |
| --- | --- | --- | --- |
| Sort Button (favorite tab) | `ID_SORT_ITEMS` (`364`) | `"btn_sort"` | `UIBitmapButton` |
| Expand Inventory Button | `ID_EXTEND_INVENTORY` (`545`) | `"btn_extend"` | `UIBitmapButton` |
| Compare Items Checkbox | `ID_ITEM_COMPARE` (`456`) | `"chk_item_compare"` | `UICheckBox` |
| Trade Lock Button (favorite tab) | `ID_TOGGLE_ITEM_TRADE_LOCK` (`507`) | `"btn_trade_lock"` | `UIBitmapButton` |
| Drop Lock Checkbox | `ID_CHECK` (`213`) | `"chk_lock_drop"` | `UICheckBox` |
| Base / Pin Button | `ID_BASE` (`200`) | `"btn_base"` | `UIBitmapButton` |
| Minimize Button | `ID_MINI` (`202`) | `"btn_minimize"` | `UIBitmapButton` |
| Close Button | `ID_CLOSE` (`201`) | `"btn_close"` | `UIBitmapButton` |
| Category Tabs (Use / Equip / Etc / Fav) | *(default 600)* | `"tabs"` | `UITabControl` |
| Scrollbar | *(default 600)* | `"scrollbar"` | `UIScrollBar` |
| Resize Handle | *(default 600)* | `"resizer"` | `UIResizer` |
| Sell Lock Notice | *(dynamic)* | `"lock_notice"` | `UINoticeMessageBox_LockSellItem` |

---

## 7. Extending to Other Interfaces

1. Create `data/Interface/<folder>/layout.lua` (for example `equipment`, `status`, `skill`, `chat`, `minimap`, `basicinfo`, `shortcut`, `option` — or register any other `WID_*` in `core/api.lua` via `UI.RegisterWindow(wid, "name")`).
2. Start with `window:DumpTree()` inside `OnApply(window)` and open the window in-game to inspect all child controls, IDs, C++ types, and coordinates in `RoPluginHost.log`.
3. Customize positions, sizes, opacity, borders, backgrounds, text, buttons, tabs, and scrollbars, and iterate live with `/reloadui <folder>`.

---

## 8. Building and Installing

```powershell
cd rodecomp-plugins
python scripts/build.py --plugin LuaUI
python scripts/build.py --no-exe --plugin LuaUI --install "C:\Games\Ragnarok"
```

Then copy `Plugins/Interface/LuaUI/data/Interface/` into `C:\Games\Ragnarok\data\Interface\`, launch the client, and verify `RoPluginHost.log` and `plugins/status.txt` (`LuaUI ... loaded`).
