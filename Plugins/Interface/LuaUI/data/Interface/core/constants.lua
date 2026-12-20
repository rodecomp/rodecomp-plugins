-- data/Interface/core/constants.lua
-- Shared constants for LuaUI layouts.
-- C++ also injects all major WID_* and ID_* globals; this file adds semantic control names
-- and additional WindowId / UIID aliases for convenience.

local Constants = {
  -- Semantic control names registered for Inventory (WID_ITEMWND)
  InventoryControls = {
    RESIZER       = "resizer",
    SCROLLBAR     = "scrollbar",
    TABS          = "tabs",
    BTN_BASE      = "btn_base",
    BTN_MINIMIZE  = "btn_minimize",
    BTN_CLOSE     = "btn_close",
    CHK_LOCK_DROP = "chk_lock_drop",
    CHK_COMPARE   = "chk_item_compare",
    BTN_EXTEND    = "btn_extend",
    BTN_TRADELOCK = "btn_trade_lock",
    BTN_SORT      = "btn_sort",
    LOCK_NOTICE   = "lock_notice",
  },

  -- Standard control names auto-assigned on any window
  CommonControls = {
    RESIZER      = "resizer",
    SCROLLBAR    = "scrollbar",
    TABS         = "tabs",
    BTN_BASE     = "btn_base",
    BTN_MINIMIZE = "btn_minimize",
    BTN_CLOSE    = "btn_close",
    BTN_OK       = "btn_ok",
    BTN_CANCEL   = "btn_cancel",
  },

  -- Button states (match ButtonState.h)
  ButtonState = {
    NORMAL   = BTN_NORMAL or 0,
    HOVER    = BTN_HOVER or 1,
    PRESSED  = BTN_PRESSED or 2,
    DISABLED = BTN_DISABLED or 3,
  },
}

UI_CONSTANTS = Constants
return Constants
