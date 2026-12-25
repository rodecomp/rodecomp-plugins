// WindowFrame: owns the game window's frame and its WindowProc hook. Dependent plugins ("WindowFrame" in their
// [dependencies]) use this API instead of hooking WindowProc themselves.
#ifndef WINDOWFRAME_API_H
#define WINDOWFRAME_API_H

#ifdef WINDOWFRAME_EXPORTS
#define WINDOWFRAME_API extern "C" __declspec(dllexport)
#else
#define WINDOWFRAME_API extern "C" __declspec(dllimport)
#endif

// Whether the windowed game has the resizable frame (the SysMenu setting): only then can its edges be dragged.
WINDOWFRAME_API bool WindowFrame_Resizable();

// Called while the user drags an edge or corner of the resizable frame (WM_SIZING): `edge` is the WMSZ_* edge and
// `rect` the outer window rectangle Windows proposes, which the callback may change (e.g. to keep a ratio).
using WindowFrameSizingCallback = void (*)(int edge, struct tagRECT* rect);
// Called once the user released the frame (WM_EXITSIZEMOVE) or maximized/restored the window, with the new client size.
using WindowFrameResizedCallback = void (*)(int clientWidth, int clientHeight);
// Called for a maximize (SC_MAXIMIZE or a double-click on the title bar) instead of Windows' own maximize; the
// callback places the window itself. Without one, maximize is Windows' as before.
using WindowFrameMaximizeCallback = void (*)();

// One of each; a later registration replaces the earlier one. Register from RoPlugin_Init.
WINDOWFRAME_API void WindowFrame_OnSizing(WindowFrameSizingCallback callback);
WINDOWFRAME_API void WindowFrame_OnResized(WindowFrameResizedCallback callback);
WINDOWFRAME_API void WindowFrame_OnMaximize(WindowFrameMaximizeCallback callback);
// (2.3.0) Removes everything the calling plugin registered; a dependent with unload = "live" calls it from
// RoPlugin_Shutdown. A callback another plugin registered since stays.
WINDOWFRAME_API void WindowFrame_RemoveAll();

#endif
