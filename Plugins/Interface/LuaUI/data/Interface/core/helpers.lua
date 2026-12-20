-- data/Interface/core/helpers.lua
-- Utility helpers for positioning, anchoring, safe control manipulation, and colors.

local Helpers = {}

--- Safely move and optionally resize a child control if it exists.
function Helpers.Place(parent, idOrName, x, y, w, h)
  if not parent or not parent:IsValid() then return nil end
  local child = parent:FindChild(idOrName)
  if not child then return nil end
  if w and h then
    child:SetBounds(x, y, w, h)
  else
    child:Move(x, y)
  end
  return child
end

--- Anchor a child control relative to the parent's edges.
--- opts: { left, right, top, bottom, width, height }
function Helpers.Anchor(parent, idOrName, opts)
  if not parent or not parent:IsValid() then return nil end
  local child = parent:FindChild(idOrName)
  if not child then return nil end

  local pw, ph = parent:GetSize()
  local cw, ch = child:GetSize()
  local w = opts.width or cw
  local h = opts.height or ch

  if opts.left ~= nil and opts.right ~= nil and not opts.width then
    w = math.max(1, pw - opts.left - opts.right)
  end
  if opts.top ~= nil and opts.bottom ~= nil and not opts.height then
    h = math.max(1, ph - opts.top - opts.bottom)
  end

  local x = opts.left or 0
  if opts.left == nil and opts.right ~= nil then
    x = pw - w - opts.right
  end

  local y = opts.top or 0
  if opts.top == nil and opts.bottom ~= nil then
    y = ph - h - opts.bottom
  end

  if w ~= cw or h ~= ch then
    child:SetBounds(x, y, w, h)
  else
    child:Move(x, y)
  end
  return child
end

--- Center a window on screen.
function Helpers.CenterOnScreen(window)
  if not window or not window:IsValid() then return end
  local sw, sh = UI.GetScreenSize()
  local w, h = window:GetSize()
  window:Move(math.floor((sw - w) / 2), math.floor((sh - h) / 2))
end

--- Safely hide a child control if present.
function Helpers.Hide(parent, idOrName)
  local child = parent and parent:FindChild(idOrName)
  if child then
    child:Hide()
  end
  return child
end

--- Safely show a child control if present.
function Helpers.Show(parent, idOrName)
  local child = parent and parent:FindChild(idOrName)
  if child then
    child:Show()
  end
  return child
end

--- Apply a bitmap only if the image file exists (prevents missing-asset errors during WIP themes).
function Helpers.TryBitmap(control, path, state, resize)
  if not control or not path then return false end
  if UI.ImageExists(path) then
    control:SetBitmap(path, state, resize)
    return true
  end
  return false
end

--- Apply normal/hover/pressed/disabled bitmaps only when the normal asset exists.
function Helpers.TryBitmaps(control, normal, hover, pressed, disabled, resize)
  if not control or not normal then return false end
  if UI.ImageExists(normal) then
    control:SetBitmaps(normal, hover or normal, pressed or hover or normal, disabled, resize)
    return true
  end
  return false
end

UI_HELPERS = Helpers
return Helpers
