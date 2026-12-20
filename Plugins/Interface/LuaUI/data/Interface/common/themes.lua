-- data/Interface/common/themes.lua
-- Shared visual themes usable across inventory, equipment, status, skill, chat, etc.

local Themes = {}

Themes.DarkObsidian = {
  name = "DarkObsidian",
  opacity = 0.96,
  windowBg = "#1A1E29",
  headerBg = "#232938",
  footerBg = "#161A24",
  border = "#3E4A63",
  divider = "#2F384D",
  accent = "#4E8DF5",
  textPrimary = "#E8EEF8",
  textMuted = "#9AA7BF",
  textDanger = "#FF5C5C",
  slotBg = "#222836",
  slotBorder = "#374157",
  tab = {
    activeFill = "#2F3950",
    inactiveFill = "#1C212E",
    activeBorder = "#4E8DF5",
    inactiveBorder = "#323C52",
    activeText = "#FFFFFF",
    inactiveText = "#9AA7BF",
  },
  scrollbar = {
    track = "#141821",
    thumb = "#4A5875",
    arrow = "#2C354A",
    border = "#2A3245",
  },
}

Themes.ClassicParchment = {
  name = "ClassicParchment",
  opacity = 0.98,
  windowBg = "#F3EBD8",
  headerBg = "#DFCFAF",
  footerBg = "#E6D9BC",
  border = "#8C7450",
  divider = "#B8A27A",
  accent = "#9C5B2B",
  textPrimary = "#2E2418",
  textMuted = "#6E5A3E",
  textDanger = "#C02828",
  slotBg = "#E8DEC5",
  slotBorder = "#A89068",
  tab = {
    activeFill = "#F3EBD8",
    inactiveFill = "#D8C7A4",
    activeBorder = "#8C7450",
    inactiveBorder = "#A89068",
    activeText = "#2E2418",
    inactiveText = "#6E5A3E",
  },
  scrollbar = {
    track = "#DFD2B5",
    thumb = "#9E845C",
    arrow = "#BFA780",
    border = "#8C7450",
  },
}

Themes.ModernLight = {
  name = "ModernLight",
  opacity = 0.98,
  windowBg = "#F6F8FBF5",
  headerBg = "#FFFFFFD8",
  footerBg = "#EFF3F9E6",
  border = "#CBD5E1E8",
  innerBorder = "#FFFFFFAA",
  divider = "#E2E8F0FF",
  accent = "#3B82F6",
  accentSoft = "#EFF6FFFF",
  textPrimary = "#0F172A",
  textSecondary = "#334155",
  textMuted = "#64748B",
  textDanger = "#EF4444",
  zenyColor = "#B45309",
  panelBg = "#EDF2F7CC",
  panelBorder = "#D8E1ECFF",
  slotBg = "#FFFFFFE6",
  slotBorder = "#D3DCE8FF",
  slotHoverBg = "#DBEAFEAA",
  slotHoverBorder = "#3B82F6FF",
  slotSelectedBg = "#FEF3C799",
  slotSelectedBorder = "#F59E0BFF",
  category = {
    bg = "#FFFFFFD8",
    activeBg = "#EFF6FFFF",
    hoverBg = "#F1F5F9FF",
    border = "#DCE4EEFF",
    activeBorder = "#3B82F6FF",
    text = "#334155FF",
    activeText = "#1D4ED8FF",
    count = "#64748BFF",
    activeCount = "#2563EBFF",
  },
  search = {
    bg = "#FFFFFFFF",
    focusBg = "#FFFFFFFF",
    border = "#CBD5E1FF",
    focusBorder = "#3B82F6FF",
    text = "#0F172AFF",
    placeholder = "#94A3B8FF",
  },
  weight = {
    track = "#C8D1DCFF",
    normal = "#64748BFF",
    warn50 = "#F59E0BFF",
    warn90 = "#EF4444FF",
    text = "#2B3445FF",
    status = "#8A94A6FF",
  },
  tab = {
    activeFill = "#EFF6FF",
    inactiveFill = "#FFFFFF",
    activeBorder = "#3B82F6",
    inactiveBorder = "#CBD5E1",
    activeText = "#1D4ED8",
    inactiveText = "#475569",
  },
  scrollbar = {
    track = "#E2E8F0",
    thumb = "#94A3B8",
    arrow = "#CBD5E1",
    border = "#CBD5E1",
  },
}

-- Change Active to switch themes globally across all layouts using common.themes
Themes.Active = Themes.DarkObsidian

return Themes
