-- data/Interface/inventory/layout.lua
-- Layout customizável do Inventário (WID_ITEMWND) com sistema de PRESETS.
-- Troque ACTIVE_PRESET entre 1, 2 e 3 e digite /reloadui inventory no chat!

local Themes  = require("common.themes")
local Fonts   = require("common.fonts")
local Buttons = require("common.buttons")
local Helpers = require("core.helpers")

local T = Themes.Active
local L = Themes.ModernLight

-- ============================================================================
-- 1. PRESETS INTERFACE
--    1 = PRESET 1 - ORIGINAL DO RO (100% fiel ao cliente clássico)
--    2 = PRESET 2 - CUSTOM MODERNA DARK (foto cover + tint, bordas, slots translúcidos, hover e sombra)
--    3 = PRESET 3 - MODERN LIGHT COMPLETO (grade 3x3 de categorias com contadores, busca ao vivo,
--                   grade 10x5 arredondada com hover/sombra/badges e rodapé com peso + barra + Zeny)
-- ============================================================================
local ACTIVE_PRESET = 3

local PRESETS = {}

-- ----------------------------------------------------------------------------
-- PRESET 1 - ORIGINAL DO RO
-- ----------------------------------------------------------------------------
PRESETS[1] = {
  name = "Original do RO",

  WINDOW = {
    width     = 280,   -- largura original: 280 (7 colunas x 32px)
    height    = 230,   -- altura inicial mostrando as 4 abas
    minWidth  = 232,
    minHeight = 140,
    maxWidth  = 900,
    maxHeight = 720,
    headerH   = 17,    -- titlebar_mid.bmp = 12x17
    footerH   = 21,    -- btnbar_mid.bmp = 21x21
    opacity   = 1.0,
  },

  BACKGROUND = {
    useOriginalFrame = true,
    showTitleBar     = true,
    showBottomBar    = true,
    color            = "#FFFFFF",
    image            = nil,
    mode             = "cover",
    opacity          = 1.0,
    tint             = nil,
    slice            = { left = 12, top = 28, right = 12, bottom = 30 },
  },

  BARS = {
    enabled    = false,
    headerBg   = "#141926CC",
    headerLine = "#4E8DF566",
    footerBg   = "#10141FD8",
    footerLine = "#4E8DF555",
  },

  BORDER = {
    enabled        = false,
    color          = "#4E8DF5CC",
    thickness      = 1,
    rounded        = false,
    radius         = 0,
    innerColor     = "#FFFFFF22",
    innerThickness = 1,
  },

  TITLE = {
    useOriginal = true,
    text        = "Inventario",
    x           = 18,
    y           = 3,
    color       = "#000000FF",
    fontFamily  = 0,
    fontSize    = 12,
    bold        = false,
  },

  TABS = {
    useOriginal   = true,
    x             = 3,
    y             = 18,
    layout        = "vertical",   -- "vertical" | "horizontal"
    mode          = "text",       -- "text" | "icon" | "both"
    textDirection = "vertical",   -- "auto" | "horizontal" | "vertical" | "sideways" | "rotate270"
    texts         = { "Use", "Eqp", "Etc", "Fav" },
    tabWidth      = 17,
    tabHeight     = 0,            -- 0 = automático pelo texto
    iconWidth     = 16,
    iconHeight    = 16,
    iconGap       = 4,
    spacing       = 0,
    fontSize      = 11,
    bold          = false,
    horizontalTextInVertical = false,
    colors = {
      activeFill     = "#FFFFFF",
      inactiveFill   = "#E6E6E6",
      activeBorder   = "#808080",
      inactiveBorder = "#B0B0B0",
      activeText     = "#000000",
      inactiveText   = "#404040",
    },
    icons = {
      { normal = "Interface/inventory/images/tab_use.bmp",   active = "Interface/inventory/images/tab_use_on.bmp" },
      { normal = "Interface/inventory/images/tab_equip.bmp", active = "Interface/inventory/images/tab_equip_on.bmp" },
      { normal = "Interface/inventory/images/tab_etc.bmp",   active = "Interface/inventory/images/tab_etc_on.bmp" },
      { normal = "Interface/inventory/images/tab_fav.bmp",   active = "Interface/inventory/images/tab_fav_on.bmp" },
    },
  },

  CATEGORY_GRID = { enabled = false },
  SEARCH_BAR    = { enabled = false },
  WEIGHT_BAR    = { visible = false },
  ZENY_TEXT     = { visible = false },

  GRID = {
    autoOrigin          = false,
    x                   = 40,
    y                   = 17,
    cellWidth           = 32,
    cellHeight          = 32,
    gapX                = 0,
    gapY                = 0,
    slotRadius          = 0,
    iconOffsetX         = 4,
    iconOffsetY         = 4,
    rightMargin         = 16,
    bottomMargin        = 21,
    slotMode            = "original", -- "original" | "color" | "bitmap"
    slotColor           = "#12182699",
    slotBorderColor     = "#5B74A888",
    slotBorderThickness = 1,
    slotBitmap          = "Interface/inventory/images/slot.bmp",
    lockedSlotBitmap    = "Interface/inventory/images/slot_locked.bmp",
    hoverEnabled        = false,
    hoverColor          = "#4E8DF544",
    hoverBorderColor    = "#7AB2FFFF",
    selectedCustom      = false,
    selectedColor       = "#F5C24E33",
    selectedBorderColor = "#F5C24EFF",
    panelBgColor        = nil,
    panelBorderColor    = nil,
    panelRadius         = 0,
    panelPadding        = 0,
  },

  ITEMS = {
    enabled          = false,
    iconSize         = 24,
    shadowType       = "drop",        -- "none" | "drop" | "ellipse"
    shadowColor      = "#000000BB",
    shadowOffsetX    = 1,
    shadowOffsetY    = 2,
    shadowBlur       = 1,             -- 0, 1 ou 2
    showQuantity     = true,
    qtyOffsetX       = 0,
    qtyOffsetY       = 0,
    qtyFontFamily    = 0,
    qtyFontSize      = 11,
    qtyBold          = false,
    qtyColor         = "#000000FF",
    qtyOutline       = true,
    qtyOutlineColor  = "#FFFFFFFF",
    qtyAlign         = "right",       -- "left" | "center" | "right"
    damagedTint      = "#FF202066",
    unidentifiedTint = "#3898FF55",
  },

  COUNT_TEXT = {
    visible    = true,
    anchor     = "footer", -- "footer" | "headerRight"
    x          = 35,
    yFromBot   = 15,
    fontFamily = 0,
    fontSize   = 11,
    bold       = false,
    color      = "#232323FF",
    maxColor   = "#000000FF",
    fullColor  = "#FF0000FF",
  },

  BUTTONS = {
    layoutMode = "original", -- "original" | "custom" | "modern"
    base       = { x = 3,   y = 3,  w = 11,  h = 11,  fromRight = false, fromBottom = false },
    minimize   = { x = 27,  y = 3,  w = 11,  h = 11,  fromRight = true,  fromBottom = false },
    close      = { x = 14,  y = 3,  w = 11,  h = 11,  fromRight = true,  fromBottom = false },
    extend     = { x = 23,  y = 17, w = nil, h = nil, fromRight = false, fromBottom = true  },
    lockDrop   = { x = 79,  y = 16, w = 14,  h = 11,  fromRight = false, fromBottom = true  },
    compare    = { x = 103, y = 17, w = 12,  h = 12,  fromRight = false, fromBottom = true  },
    tradeLock  = { x = 124, y = 19, w = nil, h = nil, fromRight = false, fromBottom = true  },
    sort       = { x = 157, y = 19, w = nil, h = nil, fromRight = false, fromBottom = true  },
    resizer    = { x = 15,  y = 15, w = 16,  h = 16,  fromRight = true,  fromBottom = true  },
  },

  SCROLLBAR = {
    xFromRight      = 15,
    y               = 17,
    width           = 13,
    matchGridY      = false,
    bottomPad       = 0,
    useCustomColors = false,
    colors          = T.scrollbar,
  },

  SKINS = {
    useCustomSkins = false,
    closeNormal    = "Interface/inventory/images/btn_close.bmp",
    closeHover     = "Interface/inventory/images/btn_close_hover.bmp",
    miniNormal     = "Interface/inventory/images/btn_mini.bmp",
    miniHover      = "Interface/inventory/images/btn_mini_hover.bmp",
    extendNormal   = "Interface/inventory/images/btn_extend.bmp",
    extendHover    = "Interface/inventory/images/btn_extend_hover.bmp",
    sortNormal     = "Interface/inventory/images/btn_sort.bmp",
    sortHover      = "Interface/inventory/images/btn_sort_hover.bmp",
  },
}

-- ----------------------------------------------------------------------------
-- PRESET 2 - CUSTOM MODERNA DARK (foto cover + tint, bordas, slots translúcidos, hover e sombra)
-- ----------------------------------------------------------------------------
PRESETS[2] = {
  name = "Custom Moderna Dark",

  WINDOW = {
    width     = 468,
    height    = 386,
    minWidth  = 300,
    minHeight = 200,
    maxWidth  = 900,
    maxHeight = 720,
    headerH   = 26,
    footerH   = 30,
    opacity   = T.opacity,
  },

  BACKGROUND = {
    useOriginalFrame = false,
    showTitleBar     = false,
    showBottomBar    = false,
    color            = T.windowBg,
    image            = "Interface/inventory/images/background.bmp", -- troque por qualquer foto .bmp/.png/.jpg/.tga
    mode             = "cover",      -- "cover" | "contain" | "nineslice" | "stretch" | "tile" | "direct"
    opacity          = 1.0,
    tint             = "#0A0E1788",  -- véu translúcido sobre a foto para dar contraste aos itens
    slice            = { left = 12, top = 28, right = 12, bottom = 30 },
  },

  BARS = {
    enabled    = true,
    headerBg   = "#141926CC",
    headerLine = "#4E8DF566",
    footerBg   = "#10141FD8",
    footerLine = "#4E8DF555",
  },

  BORDER = {
    enabled        = true,
    color          = "#4E8DF5CC", -- borda externa translúcida
    thickness      = 1,
    rounded        = false,
    radius         = 0,
    innerColor     = "#FFFFFF22", -- borda interna sutil
    innerThickness = 1,
  },

  TITLE = {
    useOriginal = false,
    text        = "Inventario",
    x           = 26,
    y           = 6,
    color       = T.textPrimary,
    fontFamily  = Fonts.Title.family,
    fontSize    = Fonts.Title.size,
    bold        = true,
  },

  TABS = {
    useOriginal   = false,
    x             = 10,
    y             = 32,
    layout        = "horizontal",     -- "horizontal" | "vertical"
    mode          = "both",           -- "text" | "icon" | "both"
    textDirection = "auto",           -- "auto" | "horizontal" | "vertical" | "sideways" | "rotate270"
    texts         = { "Use", "Equip", "Outros", "Fav" },
    tabWidth      = 82,
    tabHeight     = 24,
    iconWidth     = 16,
    iconHeight    = 16,
    iconGap       = 4,
    spacing       = 3,
    fontSize      = 11,
    bold          = false,
    horizontalTextInVertical = false,
    colors        = T.tab,
    icons = {
      { normal = "Interface/inventory/images/tab_use.bmp",   active = "Interface/inventory/images/tab_use_on.bmp" },
      { normal = "Interface/inventory/images/tab_equip.bmp", active = "Interface/inventory/images/tab_equip_on.bmp" },
      { normal = "Interface/inventory/images/tab_etc.bmp",   active = "Interface/inventory/images/tab_etc_on.bmp" },
      { normal = "Interface/inventory/images/tab_fav.bmp",   active = "Interface/inventory/images/tab_fav_on.bmp" },
    },
  },

  CATEGORY_GRID = { enabled = false },
  SEARCH_BAR    = { enabled = false },
  WEIGHT_BAR    = { visible = false },
  ZENY_TEXT     = { visible = false },

  GRID = {
    autoOrigin          = true,
    x                   = 10,
    y                   = 62,
    cellWidth           = 34,
    cellHeight          = 34,
    gapX                = 3,
    gapY                = 3,
    slotRadius          = 4,
    iconOffsetX         = 5,
    iconOffsetY         = 5,
    rightMargin         = 22,
    bottomMargin        = 36,
    slotMode            = "color",
    slotColor           = "#12182699",
    slotBorderColor     = "#5B74A888",
    slotBorderThickness = 1,
    slotBitmap          = "Interface/inventory/images/slot.bmp",
    lockedSlotBitmap    = "Interface/inventory/images/slot_locked.bmp",
    hoverEnabled        = true,
    hoverColor          = "#4E8DF544",
    hoverBorderColor    = "#7AB2FFFF",
    selectedCustom      = true,
    selectedColor       = "#F5C24E33",
    selectedBorderColor = "#F5C24EFF",
    panelBgColor        = nil,
    panelBorderColor    = nil,
    panelRadius         = 0,
    panelPadding        = 0,
  },

  ITEMS = {
    enabled          = true,
    iconSize         = 24,
    shadowType       = "drop",
    shadowColor      = "#000000BB",
    shadowOffsetX    = 1,
    shadowOffsetY    = 2,
    shadowBlur       = 1,
    showQuantity     = true,
    qtyOffsetX       = 0,
    qtyOffsetY       = 0,
    qtyFontFamily    = 0,
    qtyFontSize      = 11,
    qtyBold          = false,
    qtyColor         = "#FFFFFFFF",
    qtyOutline       = true,
    qtyOutlineColor  = "#000000FF",
    qtyAlign         = "right",
    damagedTint      = "#FF202066",
    unidentifiedTint = "#3898FF55",
  },

  COUNT_TEXT = {
    visible    = true,
    anchor     = "footer",
    x          = 36,
    yFromBot   = 20,
    fontFamily = Fonts.Small.family,
    fontSize   = Fonts.Small.size,
    bold       = false,
    color      = T.textPrimary,
    maxColor   = T.textMuted,
    fullColor  = T.textDanger,
  },

  BUTTONS = {
    layoutMode = "custom",
    base       = { w = 13, h = 13 },
    minimize   = { w = 16, h = 16 },
    close      = { w = 16, h = 16 },
    extend     = { w = 18, h = 18 },
    lockDrop   = { w = 14, h = 11 },
    compare    = { w = 14, h = 14 },
    tradeLock  = { w = 22, h = 18 },
    sort       = { w = 20, h = 20 },
    resizer    = { w = 16, h = 16 },
  },

  SCROLLBAR = {
    xFromRight      = 18,
    y               = 62,
    width           = 12,
    matchGridY      = true,
    bottomPad       = 6,
    useCustomColors = true,
    colors          = T.scrollbar,
  },

  SKINS = {
    useCustomSkins = true,
    closeNormal    = "Interface/inventory/images/btn_close.bmp",
    closeHover     = "Interface/inventory/images/btn_close_hover.bmp",
    miniNormal     = "Interface/inventory/images/btn_mini.bmp",
    miniHover      = "Interface/inventory/images/btn_mini_hover.bmp",
    extendNormal   = "Interface/inventory/images/btn_extend.bmp",
    extendHover    = "Interface/inventory/images/btn_extend_hover.bmp",
    sortNormal     = "Interface/inventory/images/btn_sort.bmp",
    sortHover      = "Interface/inventory/images/btn_sort_hover.bmp",
  },
}

-- ----------------------------------------------------------------------------
-- PRESET 3 - MODERN LIGHT COMPLETO
--   - Card claro translúcido com cantos arredondados (Themes.ModernLight)
--   - Grade 3x3 de categorias com contadores dinâmicos
--   - Barra de busca em tempo real ("Search items...")
--   - Grade 10x5 de slots arredondados com painel externo, hover, sombra nos ícones
--     e badges de cartas, não identificado ([?]) e refino (+N)
--   - Contador "atual/máx" no cabeçalho e rodapé com peso + barra + NORMAL + Zeny
-- ----------------------------------------------------------------------------
PRESETS[3] = {
  name = "Modern Light Completo",

  WINDOW = {
    width     = 434,   -- 10 colunas x 34px + gaps + scrollbar
    height    = 448,   -- cabeçalho (44) + 3x3 categorias + busca + 5 linhas + rodapé (54)
    minWidth  = 340,
    minHeight = 360,
    maxWidth  = 900,
    maxHeight = 760,
    headerH   = 44,
    footerH   = 54,
    opacity   = L.opacity,
  },

  BACKGROUND = {
    useOriginalFrame = false,
    showTitleBar     = false,
    showBottomBar    = false,
    color            = L.windowBg,
    image            = nil,          -- opcional: coloque uma foto aqui com mode = "cover" e tint = "#F6F8FBD8"
    mode             = "cover",
    opacity          = 1.0,
    tint             = "#F6F8FBD8",
    slice            = { left = 12, top = 28, right = 12, bottom = 30 },
  },

  BARS = {
    enabled    = true,
    headerBg   = L.headerBg,
    headerLine = nil,      -- sem linha abaixo do nome do inventário
    footerBg   = L.footerBg,
    footerLine = L.divider,
  },

  BORDER = {
    enabled        = true,
    color          = L.border,
    thickness      = 1,
    rounded        = true,
    radius         = 10,
    innerColor     = L.innerBorder,
    innerThickness = 1,
  },

  -- Ícone no topo esquerdo (substitui a bolinha azul padrão do RO; mude width/height ou image livremente)
  HEADER_ICON = {
    enabled        = true,
    hideBaseButton = true,
    image          = "Interface/inventory/images/icon_inventory.bmp",
    x              = 12,
    y              = 6,
    width          = 32,
    height         = 32,
    transparent    = true,
  },

  TITLE = {
    useOriginal = false,
    text        = "Inventory",
    x           = 50,
    y           = 15,
    color       = L.textPrimary,
    fontFamily  = Fonts.Title.family,
    fontSize    = 13,
    bold        = true,
  },

  TABS = {
    useOriginal = false,
    hidden      = true, -- substituído pela grade 3x3 de categorias abaixo
  },

  -- Grade de categorias clicável (3 colunas x 3 linhas)
  CATEGORY_GRID = {
    enabled           = true,
    x                 = 12,
    y                 = 50,
    rightMargin       = 12, -- width = w - x - rightMargin
    columns           = 3,
    rowHeight         = 26,
    gapX              = 6,
    gapY              = 5,
    radius            = 6,
    hideNativeTabs    = true,
    showCount         = true,
    showIcons         = false, -- mude para true se quiser exibir um ícone pequeno ao lado do nome de cada categoria
    iconSize          = 14,    -- tamanho do ícone pequeno ao lado do nome (ex.: 12, 14, 16)
    fontSize          = 11,
    bold              = false,
    bgColor           = L.category.bg,
    activeBgColor     = L.category.activeBg,
    hoverBgColor      = L.category.hoverBg,
    borderColor       = L.category.border,
    activeBorderColor = L.category.activeBorder,
    textColor         = L.category.text,
    activeTextColor   = L.category.activeText,
    countColor        = L.category.count,
    activeCountColor  = L.category.activeCount,
    -- Para usar ícones nas categorias, defina showIcons = true acima e coloque os arquivos .bmp/.png/.tga/.jpg abaixo
    categories = {
      { id = "all",     label = "All",       filter = "all",     icon = "Interface/inventory/images/cat_all.bmp",     activeIcon = nil },
      { id = "healing", label = "Healing",   filter = "healing", icon = "Interface/inventory/images/cat_healing.bmp", activeIcon = nil },
      { id = "usable",  label = "Usables",   filter = "usable",  icon = "Interface/inventory/images/cat_usable.bmp",  activeIcon = nil },
      { id = "equip",   label = "Equipment", filter = "equip",   icon = "Interface/inventory/images/cat_equip.bmp",   activeIcon = nil },
      { id = "card",    label = "Cards",     filter = "card",    icon = "Interface/inventory/images/cat_card.bmp",    activeIcon = nil },
      { id = "ammo",    label = "Ammo",      filter = "ammo",    icon = "Interface/inventory/images/cat_ammo.bmp",    activeIcon = nil },
      { id = "costume", label = "Costume",   filter = "costume", icon = "Interface/inventory/images/cat_costume.bmp", activeIcon = nil },
      { id = "pet",     label = "Pet",       filter = "pet",     icon = "Interface/inventory/images/cat_pet.bmp",     activeIcon = nil },
      { id = "etc",     label = "Etc.",      filter = "etc",     icon = "Interface/inventory/images/cat_etc.bmp",     activeIcon = nil },
    },
  },

  -- Barra de busca ao vivo
  SEARCH_BAR = {
    enabled          = true,
    x                = 12,
    y                = 146,
    rightMargin      = 12, -- width = w - x - rightMargin
    height           = 28,
    radius           = 7,
    placeholder      = "Search items...",
    icon             = nil, -- opcional: "Interface/inventory/images/search.bmp"
    fontSize         = 12,
    clearButton      = true,
    bgColor          = L.search.bg,
    focusBgColor     = L.search.focusBg,
    borderColor      = L.search.border,
    focusBorderColor = L.search.focusBorder,
    textColor        = L.search.text,
    placeholderColor = L.search.placeholder,
  },

  -- Grade de slots arredondados (10x5 no tamanho padrão)
  GRID = {
    autoOrigin          = false,
    x                   = 18,
    y                   = 186,
    cellWidth           = 34,
    cellHeight          = 34,
    gapX                = 4,
    gapY                = 4,
    slotRadius          = 6,
    iconOffsetX         = 5,
    iconOffsetY         = 5,
    rightMargin         = 28,
    bottomMargin        = 64,
    slotMode            = "color",
    slotColor           = L.slotBg,
    slotBorderColor     = L.slotBorder,
    slotBorderThickness = 1,
    hoverEnabled        = true,
    hoverColor          = L.slotHoverBg,
    hoverBorderColor    = L.slotHoverBorder,
    selectedCustom      = true,
    selectedColor       = L.slotSelectedBg,
    selectedBorderColor = L.slotSelectedBorder,
    panelBgColor        = L.panelBg,
    panelBorderColor    = L.panelBorder,
    panelRadius         = 8,
    panelPadding        = 6,
  },

  -- Visual dos itens: sombra suave, quantidade legível e badges (cartas, [?], refino)
  ITEMS = {
    enabled          = true,
    iconSize         = 24,
    shadowType       = "drop",        -- "none" | "drop" | "ellipse"
    shadowColor      = "#0F172A55",
    shadowOffsetX    = 1,
    shadowOffsetY    = 2,
    shadowBlur       = 1,
    showQuantity     = true,
    qtyOffsetX       = 0,
    qtyOffsetY       = 0,
    qtyFontFamily    = 0,
    qtyFontSize      = 11,
    qtyBold          = true,
    qtyColor         = "#0F172AFF",
    qtyOutline       = true,
    qtyOutlineColor  = "#FFFFFFE6",
    qtyAlign         = "right",
    damagedTint      = "#EF444455",
    unidentifiedTint = "#3B82F638",
    cardSlots = {
      enabled     = true,
      emptyColor  = "#E2E8F0EE",
      filledColor = "#3B82F6FF",
      borderColor = "#475569CC",
      size        = 4,
      gap         = 1,
      offsetX     = -2,
      offsetY     = -2,
    },
    unidentifiedBadge = {
      enabled     = true,
      text        = "?",
      bgColor     = "#EFF6FFEE",
      borderColor = "#3B82F6CC",
      textColor   = "#1D4ED8FF",
      offsetX     = 2,
      offsetY     = 2,
    },
    refineBadge = {
      enabled      = true,
      color        = "#2563EBFF",
      outlineColor = "#FFFFFFFF",
      fontSize     = 10,
      offsetX      = 2,
      offsetY      = 1,
    },
  },

  -- Contador "34/100" no topo direito
  COUNT_TEXT = {
    visible    = true,
    anchor     = "headerRight",
    xFromRight = 114,
    y          = 16,
    fontFamily = Fonts.Small.family,
    fontSize   = 11,
    bold       = true,
    color      = L.textSecondary,
    maxColor   = L.textMuted,
    fullColor  = L.textDanger,
  },

  -- Rodapé: peso + barra fina abaixo do texto + status NORMAL em cinza ao lado
  WEIGHT_BAR = {
    visible            = true,
    x                  = 14,
    yFromBot           = 44,
    width              = 210,
    height             = 26,
    icon               = nil,
    showText           = true,
    showStatus         = true,
    statusLabels       = { normal = "NORMAL", warn50 = "50%+", warn90 = "90%+" },
    thousandsSeparator = ",",
    barX               = 0,
    barY               = 16,
    barWidth           = 118,
    barHeight          = 4,
    barRadius          = 2,
    trackColor         = L.weight.track,
    normalColor        = L.weight.normal,
    warn50Color        = L.weight.warn50,
    warn90Color        = L.weight.warn90,
    textColor          = L.weight.text,
    statusColor        = L.weight.status,
    fontSize           = 12,
    bold               = true,
  },

  -- Rodapé: Zeny alinhado à direita
  ZENY_TEXT = {
    visible            = true,
    xFromRight         = 186,
    yFromBot           = 44,
    width              = 172,
    align              = "right",
    icon               = nil,
    iconSize           = 13,
    iconGap            = 4,
    color              = L.zenyColor,
    fontSize           = 12,
    bold               = true,
    thousandsSeparator = ",",
  },

  BUTTONS = {
    layoutMode = "modern",
    base       = { w = 13, h = 13 },
    minimize   = { w = 20, h = 20 },
    close      = { w = 20, h = 20 },
    extend     = { w = 16, h = 16 },
    lockDrop   = { w = 14, h = 11 },
    compare    = { w = 14, h = 14 },
    tradeLock  = { w = 20, h = 16 },
    sort       = { w = 18, h = 18 },
    resizer    = { w = 14, h = 14 },
  },

  SCROLLBAR = {
    xFromRight      = 20,
    y               = 186,
    width           = 10,
    matchGridY      = true,
    bottomPad       = 10,
    useCustomColors = true,
    colors          = L.scrollbar,
  },

  SKINS = {
    useCustomSkins = true,
    closeNormal    = "Interface/inventory/images/btn_close_light.bmp",
    closeHover     = "Interface/inventory/images/btn_close_light_hover.bmp",
    miniNormal     = "Interface/inventory/images/btn_mini_light.bmp",
    miniHover      = "Interface/inventory/images/btn_mini_light_hover.bmp",
    extendNormal   = nil,
    extendHover    = nil,
    sortNormal     = nil,
    sortHover      = nil,
  },
}

-- ============================================================================
-- MOTOR DE APLICAÇÃO DO PRESET SELECIONADO
-- ============================================================================
local P = PRESETS[ACTIVE_PRESET] or PRESETS[1]

local function IsHorizontalTabs()
  return P.TABS.layout == "horizontal" or P.TABS.layout == "top" or P.TABS.layout == "bottom"
end

local function ResolveGridOrigins()
  if not P.GRID.autoOrigin then
    return P.GRID.x, P.GRID.y
  end
  if IsHorizontalTabs() then
    return 10, P.WINDOW.headerH + P.TABS.tabHeight + 12
  else
    return P.TABS.tabWidth + 14, P.WINDOW.headerH + 8
  end
end

local function PlaceOriginalButton(parent, idOrName, cfg, w, h)
  local x = cfg.fromRight and (w - cfg.x) or cfg.x
  local y = cfg.fromBottom and (h - cfg.y) or cfg.y
  local btn = Helpers.Place(parent, idOrName, x, y, cfg.w, cfg.h)
  if btn and cfg.w and cfg.h then
    local bw, bh = btn:GetSize()
    if bw ~= cfg.w or bh ~= cfg.h then
      btn:SetScaleBitmap(true)
    end
  end
  return btn
end

local function PlaceScaledButton(parent, idOrName, x, y, size)
  local btn = Helpers.Place(parent, idOrName, x, y, size.w, size.h)
  if btn then
    btn:SetScaleBitmap(true)
  end
  return btn
end

local function ApplyDynamicWidgets(inventory, w, h)
  -- Grade de categorias (atualiza largura responsivamente no resize)
  if P.CATEGORY_GRID and P.CATEGORY_GRID.enabled then
    local cg = P.CATEGORY_GRID
    local resolvedCats = {}
    if cg.categories then
      for i, cat in ipairs(cg.categories) do
        local entry = {
          id     = cat.id,
          label  = cat.label,
          filter = cat.filter,
        }
        if cg.showIcons then
          if cat.icon and UI.ImageExists(cat.icon) then
            entry.icon = cat.icon
          end
          if cat.activeIcon and UI.ImageExists(cat.activeIcon) then
            entry.activeIcon = cat.activeIcon
          end
        end
        resolvedCats[i] = entry
      end
    end
    inventory:SetCategoryGrid({
      enabled           = true,
      x                 = cg.x,
      y                 = cg.y,
      width             = w - cg.x - (cg.rightMargin or cg.x),
      columns           = cg.columns,
      rowHeight         = cg.rowHeight,
      gapX              = cg.gapX,
      gapY              = cg.gapY,
      radius            = cg.radius,
      hideNativeTabs    = cg.hideNativeTabs,
      showCount         = cg.showCount,
      iconSize          = cg.iconSize,
      fontSize          = cg.fontSize,
      bold              = cg.bold,
      bgColor           = cg.bgColor,
      activeBgColor     = cg.activeBgColor,
      hoverBgColor      = cg.hoverBgColor,
      borderColor       = cg.borderColor,
      activeBorderColor = cg.activeBorderColor,
      textColor         = cg.textColor,
      activeTextColor   = cg.activeTextColor,
      countColor        = cg.countColor,
      activeCountColor  = cg.activeCountColor,
      categories        = resolvedCats,
    })
  else
    inventory:SetCategoryGrid({ enabled = false })
  end

  -- Barra de busca ao vivo
  if P.SEARCH_BAR and P.SEARCH_BAR.enabled then
    local sb = P.SEARCH_BAR
    inventory:SetSearchBar({
      enabled          = true,
      x                = sb.x,
      y                = sb.y,
      width            = w - sb.x - (sb.rightMargin or sb.x),
      height           = sb.height,
      radius           = sb.radius,
      placeholder      = sb.placeholder,
      icon             = sb.icon,
      fontSize         = sb.fontSize,
      clearButton      = sb.clearButton,
      bgColor          = sb.bgColor,
      focusBgColor     = sb.focusBgColor,
      borderColor      = sb.borderColor,
      focusBorderColor = sb.focusBorderColor,
      textColor        = sb.textColor,
      placeholderColor = sb.placeholderColor,
    })
  else
    inventory:SetSearchBar({ enabled = false })
  end

  -- Barra de peso no rodapé
  if P.WEIGHT_BAR and P.WEIGHT_BAR.visible then
    local wb = P.WEIGHT_BAR
    local barW = math.min(wb.barWidth or 200, math.max(110, math.floor(w * 0.48)))
    inventory:SetWeightBar({
      visible            = true,
      x                  = wb.x,
      y                  = h - wb.yFromBot,
      width              = barW + 4,
      height             = wb.height,
      icon               = wb.icon,
      showText           = wb.showText,
      showStatus         = wb.showStatus,
      statusLabels       = wb.statusLabels,
      thousandsSeparator = wb.thousandsSeparator,
      barX               = wb.barX,
      barY               = wb.barY,
      barWidth           = barW,
      barHeight          = wb.barHeight,
      barRadius          = wb.barRadius,
      trackColor         = wb.trackColor,
      normalColor        = wb.normalColor,
      warn50Color        = wb.warn50Color,
      warn90Color        = wb.warn90Color,
      textColor          = wb.textColor,
      statusColor        = wb.statusColor,
      fontSize           = wb.fontSize,
      bold               = wb.bold,
    })
  else
    inventory:SetWeightBar({ visible = false })
  end

  -- Zeny no rodapé
  if P.ZENY_TEXT and P.ZENY_TEXT.visible then
    local zt = P.ZENY_TEXT
    inventory:SetZenyText({
      visible            = true,
      x                  = w - zt.xFromRight,
      y                  = h - zt.yFromBot,
      width              = zt.width,
      align              = zt.align,
      icon               = zt.icon,
      iconSize           = zt.iconSize,
      iconGap            = zt.iconGap,
      color              = zt.color,
      fontSize           = zt.fontSize,
      bold               = zt.bold,
      thousandsSeparator = zt.thousandsSeparator,
    })
  else
    inventory:SetZenyText({ visible = false })
  end
end

local function LayoutChildren(inventory, w, h)
  local gridX, gridY = ResolveGridOrigins()

  -- Faixas decorativas translúcidas (modo customizado)
  if not P.BACKGROUND.useOriginalFrame and P.BARS.enabled then
    local r = P.BORDER.radius or 0
    if P.BARS.headerBg then
      inventory:SetDecorRect("header_bg", 1, 1, w - 2, P.WINDOW.headerH - 1, P.BARS.headerBg, nil, 0, r)
    end
    if P.BARS.headerLine then
      inventory:SetDecorRect("header_line", 1, P.WINDOW.headerH, w - 2, 1, P.BARS.headerLine)
    else
      inventory:RemoveDecor("header_line")
    end
    if P.BARS.footerBg then
      inventory:SetDecorRect("footer_bg", 1, h - P.WINDOW.footerH, w - 2, P.WINDOW.footerH - 1, P.BARS.footerBg, nil, 0, r)
    end
    if P.BARS.footerLine then
      inventory:SetDecorRect("footer_line", 1, h - P.WINDOW.footerH, w - 2, 1, P.BARS.footerLine)
    else
      inventory:RemoveDecor("footer_line")
    end
  end

  -- Ícone customizado do cabeçalho (desenhado após header_bg para ficar nítido por cima)
  if P.HEADER_ICON and P.HEADER_ICON.enabled and P.HEADER_ICON.image and UI.ImageExists(P.HEADER_ICON.image) then
    inventory:SetDecorImage(
      "header_icon",
      P.HEADER_ICON.image,
      P.HEADER_ICON.x or 12,
      P.HEADER_ICON.y or 6,
      P.HEADER_ICON.width or 32,
      P.HEADER_ICON.height or 32,
      P.HEADER_ICON.transparent ~= false
    )
  else
    inventory:RemoveDecor("header_icon")
  end

  -- Botões e abas
  if P.BUTTONS.layoutMode == "modern" then
    local B = P.BUTTONS
    local baseBtn = inventory:FindChild("btn_base") or inventory:FindChild(ID_BASE)
    if baseBtn then
      if P.HEADER_ICON and P.HEADER_ICON.hideBaseButton then
        baseBtn:Hide()
      else
        baseBtn:Show()
        PlaceScaledButton(inventory, "btn_base", 10, math.floor((P.WINDOW.headerH - B.base.h) / 2), B.base)
      end
    end
    PlaceScaledButton(inventory, ID_CLOSE, w - B.close.w - 12, math.floor((P.WINDOW.headerH - B.close.h) / 2), B.close)
    PlaceScaledButton(inventory, ID_MINI, w - B.close.w - B.minimize.w - 18, math.floor((P.WINDOW.headerH - B.minimize.h) / 2), B.minimize)

    PlaceScaledButton(inventory, "resizer", w - B.resizer.w - 2, h - B.resizer.h - 2, B.resizer)

    -- Botões utilitários organizados no canto inferior direito (abaixo do Zeny)
    local rowY = h - 22
    local xCursor = w - B.resizer.w - 8
    xCursor = xCursor - B.sort.w
    PlaceScaledButton(inventory, ID_SORT_ITEMS, xCursor, rowY, B.sort)
    xCursor = xCursor - B.tradeLock.w - 5
    PlaceScaledButton(inventory, ID_TOGGLE_ITEM_TRADE_LOCK, xCursor, rowY + 1, B.tradeLock)
    xCursor = xCursor - B.compare.w - 6
    PlaceScaledButton(inventory, ID_ITEM_COMPARE, xCursor, rowY + 2, B.compare)
    xCursor = xCursor - B.lockDrop.w - 6
    PlaceScaledButton(inventory, "chk_lock_drop", xCursor, rowY + 4, B.lockDrop)
    xCursor = xCursor - B.extend.w - 6
    PlaceScaledButton(inventory, ID_EXTEND_INVENTORY, xCursor, rowY + 1, B.extend)
  elseif P.BUTTONS.layoutMode == "custom" then
    local B = P.BUTTONS
    local baseBtn = inventory:FindChild("btn_base") or inventory:FindChild(ID_BASE)
    if baseBtn then baseBtn:Show() end
    PlaceScaledButton(inventory, "btn_base", 6, math.floor((P.WINDOW.headerH - B.base.h) / 2), B.base)
    PlaceScaledButton(inventory, ID_CLOSE, w - B.close.w - 5, math.floor((P.WINDOW.headerH - B.close.h) / 2), B.close)
    PlaceScaledButton(inventory, ID_MINI, w - B.close.w - B.minimize.w - 9, math.floor((P.WINDOW.headerH - B.minimize.h) / 2), B.minimize)

    if IsHorizontalTabs() then
      Helpers.Place(inventory, "tabs", 10, P.WINDOW.headerH + 6)
    else
      Helpers.Place(inventory, "tabs", 6, P.WINDOW.headerH + 8)
    end

    PlaceScaledButton(inventory, "resizer", w - B.resizer.w, h - B.resizer.h, B.resizer)

    local footerTop = h - P.WINDOW.footerH
    local function FooterY(btnH)
      return footerTop + math.floor((P.WINDOW.footerH - btnH) / 2)
    end
    PlaceScaledButton(inventory, ID_EXTEND_INVENTORY, 10, FooterY(B.extend.h), B.extend)
    PlaceScaledButton(inventory, "chk_lock_drop", 104, FooterY(B.lockDrop.h), B.lockDrop)
    PlaceScaledButton(inventory, ID_ITEM_COMPARE, 130, FooterY(B.compare.h), B.compare)

    local sortX = w - B.resizer.w - B.sort.w - 8
    local lockX = sortX - B.tradeLock.w - 6
    PlaceScaledButton(inventory, ID_TOGGLE_ITEM_TRADE_LOCK, lockX, FooterY(B.tradeLock.h), B.tradeLock)
    PlaceScaledButton(inventory, ID_SORT_ITEMS, sortX, FooterY(B.sort.h), B.sort)
  else
    local baseBtn = inventory:FindChild("btn_base") or inventory:FindChild(ID_BASE)
    if baseBtn then baseBtn:Show() end
    PlaceOriginalButton(inventory, "btn_base",               P.BUTTONS.base,      w, h)
    PlaceOriginalButton(inventory, ID_MINI,                  P.BUTTONS.minimize,  w, h)
    PlaceOriginalButton(inventory, ID_CLOSE,                 P.BUTTONS.close,     w, h)
    PlaceOriginalButton(inventory, "resizer",                P.BUTTONS.resizer,   w, h)
    PlaceOriginalButton(inventory, ID_EXTEND_INVENTORY,      P.BUTTONS.extend,    w, h)
    PlaceOriginalButton(inventory, "chk_lock_drop",          P.BUTTONS.lockDrop,  w, h)
    PlaceOriginalButton(inventory, ID_ITEM_COMPARE,          P.BUTTONS.compare,   w, h)
    PlaceOriginalButton(inventory, ID_TOGGLE_ITEM_TRADE_LOCK, P.BUTTONS.tradeLock, w, h)
    PlaceOriginalButton(inventory, ID_SORT_ITEMS,            P.BUTTONS.sort,      w, h)

    if P.TABS.useOriginal then
      Helpers.Place(inventory, "tabs", 3, 18)
    else
      Helpers.Place(inventory, "tabs", P.TABS.x, P.TABS.y)
    end
  end

  -- Scrollbar
  local scroll = inventory:FindChild("scrollbar")
  if scroll then
    local sbY = P.SCROLLBAR.matchGridY and gridY or P.SCROLLBAR.y
    local sbPad = P.SCROLLBAR.bottomPad or 0
    local sbH = math.max(32, h - sbY - P.WINDOW.footerH - sbPad)
    scroll:SetBounds(w - P.SCROLLBAR.xFromRight, sbY, P.SCROLLBAR.width, sbH)
  end

  -- Aviso de trava da aba pessoal
  local notice = inventory:FindChild("lock_notice")
  if notice then
    notice:Move(gridX, h - P.WINDOW.footerH - 30)
  end

  -- Contador de itens ("34/100")
  local countX = P.COUNT_TEXT.x or 35
  local countY = h - (P.COUNT_TEXT.yFromBot or 15)
  if P.COUNT_TEXT.anchor == "headerRight" then
    countX = w - (P.COUNT_TEXT.xFromRight or 104)
    countY = P.COUNT_TEXT.y or 11
  elseif P.BUTTONS.layoutMode == "custom" then
    countY = (h - P.WINDOW.footerH) + math.floor((P.WINDOW.footerH - P.COUNT_TEXT.fontSize) / 2)
  end
  inventory:SetItemCountText({
    visible    = P.COUNT_TEXT.visible,
    x          = countX,
    y          = countY,
    fontFamily = P.COUNT_TEXT.fontFamily,
    fontSize   = P.COUNT_TEXT.fontSize,
    bold       = P.COUNT_TEXT.bold,
    color      = P.COUNT_TEXT.color,
    maxColor   = P.COUNT_TEXT.maxColor,
    fullColor  = P.COUNT_TEXT.fullColor,
  })

  ApplyDynamicWidgets(inventory, w, h)
end

function OnApply(inventory)
  inventory:SetSizeConstraints(P.WINDOW.minWidth, P.WINDOW.minHeight, P.WINDOW.maxWidth, P.WINDOW.maxHeight)
  if P.WINDOW.width and P.WINDOW.height then
    inventory:SetSize(P.WINDOW.width, P.WINDOW.height)
  end
  inventory:SetOpacity(P.WINDOW.opacity)

  -- Fundo e barras
  if P.BACKGROUND.useOriginalFrame then
    inventory:ClearBackground()
    inventory:SetTitleBarVisible(P.BACKGROUND.showTitleBar)
    inventory:SetBottomBarVisible(P.BACKGROUND.showBottomBar)
  else
    inventory:SetTitleBarVisible(false)
    inventory:SetBottomBarVisible(false)
    if P.BACKGROUND.color then
      inventory:SetBackgroundColor(P.BACKGROUND.color)
    end
    if P.BACKGROUND.image and UI.ImageExists(P.BACKGROUND.image) then
      inventory:SetBackground(P.BACKGROUND.image, {
        mode        = P.BACKGROUND.mode,
        opacity     = P.BACKGROUND.opacity,
        tint        = P.BACKGROUND.tint,
        slice       = P.BACKGROUND.slice,
        transparent = false,
      })
    end
  end

  inventory:SetDragBarHeight(P.WINDOW.headerH)

  -- Borda externa + interna + cantos arredondados
  if P.BORDER.enabled then
    inventory:SetBorder({
      color          = P.BORDER.color,
      thickness      = P.BORDER.thickness,
      rounded        = P.BORDER.rounded,
      radius         = P.BORDER.radius,
      innerColor     = P.BORDER.innerColor,
      innerThickness = P.BORDER.innerThickness,
    })
  end

  -- Título
  if not P.TITLE.useOriginal then
    inventory:SetTitleText(P.TITLE.text, {
      x          = P.TITLE.x,
      y          = P.TITLE.y,
      color      = P.TITLE.color,
      fontFamily = P.TITLE.fontFamily,
      fontSize   = P.TITLE.fontSize,
      bold       = P.TITLE.bold,
    })
  end

  -- Grade de slots
  local gridX, gridY = ResolveGridOrigins()
  local gridOpts = {
    x                   = gridX,
    y                   = gridY,
    cellWidth           = P.GRID.cellWidth,
    cellHeight          = P.GRID.cellHeight,
    gapX                = P.GRID.gapX,
    gapY                = P.GRID.gapY,
    slotRadius          = P.GRID.slotRadius or 0,
    iconOffsetX         = P.GRID.iconOffsetX,
    iconOffsetY         = P.GRID.iconOffsetY,
    rightMargin         = P.GRID.rightMargin,
    bottomMargin        = P.GRID.bottomMargin,
    slotBorderThickness = P.GRID.slotBorderThickness,
    panelBgColor        = P.GRID.panelBgColor,
    panelBorderColor    = P.GRID.panelBorderColor,
    panelRadius         = P.GRID.panelRadius or 0,
    panelPadding        = P.GRID.panelPadding or 0,
  }
  if P.GRID.slotMode == "color" then
    gridOpts.slotColor       = P.GRID.slotColor
    gridOpts.slotBorderColor = P.GRID.slotBorderColor
  elseif P.GRID.slotMode == "bitmap" then
    if P.GRID.slotBitmap and UI.ImageExists(P.GRID.slotBitmap) then
      gridOpts.slotBitmap = P.GRID.slotBitmap
    end
    if P.GRID.lockedSlotBitmap and UI.ImageExists(P.GRID.lockedSlotBitmap) then
      gridOpts.lockedSlotBitmap = P.GRID.lockedSlotBitmap
    end
  end
  if P.GRID.hoverEnabled then
    gridOpts.hoverColor       = P.GRID.hoverColor
    gridOpts.hoverBorderColor = P.GRID.hoverBorderColor
  end
  if P.GRID.selectedCustom then
    gridOpts.selectedColor       = P.GRID.selectedColor
    gridOpts.selectedBorderColor = P.GRID.selectedBorderColor
  end
  inventory:SetItemGrid(gridOpts)

  -- Itens, sombra, quantidade e badges (cartas, [?], refino)
  if P.ITEMS.enabled then
    inventory:SetItemVisual({
      iconSize          = P.ITEMS.iconSize,
      shadowType        = P.ITEMS.shadowType,
      shadowColor       = P.ITEMS.shadowColor,
      shadowOffsetX     = P.ITEMS.shadowOffsetX,
      shadowOffsetY     = P.ITEMS.shadowOffsetY,
      shadowBlur        = P.ITEMS.shadowBlur,
      showQuantity      = P.ITEMS.showQuantity,
      qtyOffsetX        = P.ITEMS.qtyOffsetX,
      qtyOffsetY        = P.ITEMS.qtyOffsetY,
      qtyFontFamily     = P.ITEMS.qtyFontFamily,
      qtyFontSize       = P.ITEMS.qtyFontSize,
      qtyBold           = P.ITEMS.qtyBold,
      qtyColor          = P.ITEMS.qtyColor,
      qtyOutline        = P.ITEMS.qtyOutline,
      qtyOutlineColor   = P.ITEMS.qtyOutlineColor,
      qtyAlign          = P.ITEMS.qtyAlign,
      damagedTint       = P.ITEMS.damagedTint,
      unidentifiedTint  = P.ITEMS.unidentifiedTint,
      cardSlots         = P.ITEMS.cardSlots,
      unidentifiedBadge = P.ITEMS.unidentifiedBadge,
      refineBadge       = P.ITEMS.refineBadge,
    })
  end

  -- Abas nativas
  local tabs = inventory:FindChild("tabs")
  if tabs then
    if P.TABS.hidden then
      tabs:Hide()
    elseif not P.TABS.useOriginal then
      tabs:Show()
      tabs:SetTabStyle({
        layout                   = P.TABS.layout,
        mode                     = P.TABS.mode,
        textDirection            = P.TABS.textDirection,
        texts                    = P.TABS.texts,
        tabWidth                 = P.TABS.tabWidth,
        tabHeight                = P.TABS.tabHeight,
        iconWidth                = P.TABS.iconWidth,
        iconHeight               = P.TABS.iconHeight,
        iconGap                  = P.TABS.iconGap,
        spacing                  = P.TABS.spacing,
        fontSize                 = P.TABS.fontSize,
        bold                     = P.TABS.bold,
        horizontalTextInVertical = P.TABS.horizontalTextInVertical,
        icons                    = P.TABS.icons,
        colors                   = P.TABS.colors,
      })
    else
      tabs:Show()
    end
  end

  -- Scrollbar
  if P.SCROLLBAR.useCustomColors then
    local scroll = inventory:FindChild("scrollbar")
    if scroll then
      scroll:SetScrollColors(P.SCROLLBAR.colors)
    end
  end

  -- Skins de botões
  if P.SKINS.useCustomSkins then
    if P.SKINS.closeNormal then
      Buttons.Skin(inventory, ID_CLOSE, {
        normal = P.SKINS.closeNormal, hover = P.SKINS.closeHover, pressed = P.SKINS.closeHover, scale = true,
      })
    end
    if P.SKINS.miniNormal then
      Buttons.Skin(inventory, ID_MINI, {
        normal = P.SKINS.miniNormal, hover = P.SKINS.miniHover, pressed = P.SKINS.miniHover, scale = true,
      })
    end
    if P.SKINS.extendNormal then
      Buttons.Skin(inventory, ID_EXTEND_INVENTORY, {
        normal = P.SKINS.extendNormal, hover = P.SKINS.extendHover, pressed = P.SKINS.extendHover, scale = true,
      })
    end
    if P.SKINS.sortNormal then
      Buttons.Skin(inventory, ID_SORT_ITEMS, {
        normal = P.SKINS.sortNormal, hover = P.SKINS.sortHover, pressed = P.SKINS.sortHover, scale = true,
      })
    end
  end

  local w, h = inventory:GetSize()
  LayoutChildren(inventory, w, h)
end

function OnResize(inventory, width, height)
  LayoutChildren(inventory, width, height)
end

function OnStateChange(inventory, commandId)
  local w, h = inventory:GetSize()
  LayoutChildren(inventory, w, h)
end
