-- data/Interface/common/buttons.lua
-- Reusable button styling helpers (supports external BMP/PNG/TGA/JPG skins or flat theme styling).

local Helpers = require("core.helpers")

local Buttons = {}

--- Skin a button with external state images (normal/hover/pressed/disabled), falling back gracefully
--- if the image files are not present yet.
function Buttons.Skin(window, idOrName, opts)
  local btn = window and window:FindChild(idOrName)
  if not btn then return nil end

  if opts.x and opts.y then
    if opts.w and opts.h then
      btn:SetBounds(opts.x, opts.y, opts.w, opts.h)
    else
      btn:Move(opts.x, opts.y)
    end
  elseif opts.w and opts.h then
    btn:SetSize(opts.w, opts.h)
  end

  if opts.normal then
    local applied = Helpers.TryBitmaps(btn, opts.normal, opts.hover, opts.pressed, opts.disabled, opts.resizeToImage)
    if applied and opts.scale ~= nil then
      btn:SetScaleBitmap(opts.scale)
    end
  end

  if opts.bgColor then
    btn:SetBackgroundColor(opts.bgColor)
  end
  if opts.borderColor then
    btn:SetBorder(opts.borderColor, opts.borderThickness or 1)
  end
  if opts.text then
    btn:SetText(opts.text)
  end
  if opts.textColor then
    btn:SetTextColor(opts.textColor)
  end
  if opts.tooltip then
    btn:SetTooltip(opts.tooltip)
  end
  if opts.alpha then
    btn:SetAlpha(opts.alpha)
  end
  return btn
end

return Buttons
