-- data/Interface/core/api.lua
-- High-level Lua extensions built on top of the native C++ UI table.
-- Runs automatically when LuaUI initializes and on every /reloadui.

if not UI then return end

--- Register extra WindowId -> folder mappings here if you want to customize
--- additional game windows not in the built-in table.
--- Example:
---   UI.RegisterWindow(136, "roshop")

--- Convenience helper to inspect an open window's control tree in RoPluginHost.log.
function UI.Inspect(widOrName)
  local w = UI.GetWindow(widOrName)
  if not w then
    UI.Log("UI.Inspect: window not currently open: " .. tostring(widOrName))
    return nil
  end
  w:DumpTree()
  return w
end

--- Convenience helper to apply a callback safely to a child if it exists.
function UI.WithChild(window, idOrName, fn)
  if not window or not window:IsValid() then return nil end
  local child = window:FindChild(idOrName)
  if child and type(fn) == "function" then
    fn(child)
  end
  return child
end
