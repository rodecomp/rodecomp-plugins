// LuaFiles: one hook on LuaScript::Load shared by the plugins that change which Lua files the client loads.
// Names are LuaScript::Load names: no extension (.lub, then .lua), e.g. "Lua Files\\DataInfo\\jobName"; compared
// without case. Register from RoPlugin_Init; the names are copied.
#ifndef LUAFILES_API_H
#define LUAFILES_API_H

#ifdef LUAFILES_EXPORTS
#define LUAFILES_API extern "C" __declspec(dllexport)
#else
#define LUAFILES_API extern "C" __declspec(dllimport)
#endif

// Loads `replacement` instead of `original`. A later call for the same original wins.
LUAFILES_API void LuaFiles_Replace(const char* original, const char* replacement);

// Loads `extra` into the same Lua state right after every load of `original` (whether it succeeded or not), with the
// same search options. Several files after one original load in registration order.
LUAFILES_API void LuaFiles_LoadAfter(const char* original, const char* extra);

// Loads `extra` into the same Lua state right before every load of `original`, with the same search options. Several
// files before one original load in registration order. (API 1.2.0)
LUAFILES_API void LuaFiles_LoadBefore(const char* original, const char* extra);

// A failed load of `name` (the name the client asks for, before any replacement) reports success to the client; the
// failure is still logged to the debug output. For files the client shows a message box for when they are missing.
LUAFILES_API void LuaFiles_IgnoreFailure(const char* name);

// Removes every rule the calling plugin registered (rules are tagged with the registering DLL). A dependent with
// unload = "live" calls it from RoPlugin_Shutdown. (API 1.3.0)
LUAFILES_API void LuaFiles_RemoveAll();

#endif
