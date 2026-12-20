-- data/Interface/common/fonts.lua
-- Shared font presets for consistent typography across all interfaces.

local Fonts = {
  Title = {
    family = 0,
    size = 13,
    bold = true,
  },
  Body = {
    family = 0,
    size = 12,
    bold = false,
  },
  Small = {
    family = 0,
    size = 11,
    bold = false,
  },
  Tab = {
    family = 0,
    size = 11,
    bold = false,
  },
}

function Fonts.Apply(control, preset, color)
  if not control or not preset then return end
  control:SetFont(preset.family or 0, preset.size or 12, preset.bold or false, preset.italic or false)
  if color then
    control:SetTextColor(color)
  end
end

return Fonts
