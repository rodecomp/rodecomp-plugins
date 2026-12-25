// MinResolution: the client's minimum screen resolution. Other plugins may ask for it without depending on this one
// (GetProcAddress on MinResolution.dll for "MinResolution_SmallestHeight"), falling back to the game's 664.
#ifndef MINRESOLUTION_API_H
#define MINRESOLUTION_API_H

#ifdef MINRESOLUTION_EXPORTS
#define MINRESOLUTION_API extern "C" __declspec(dllexport)
#else
#define MINRESOLUTION_API extern "C" __declspec(dllimport)
#endif

// The smallest HEIGHT the client keeps at startup; anything lower becomes the minimum size (MinWidth x MinHeight).
MINRESOLUTION_API int MinResolution_SmallestHeight();
// The MinWidth setting: the width of that minimum size, which a window resizer can use as its smallest width.
MINRESOLUTION_API int MinResolution_MinWidth();
// Replaces a saved resolution with the one the client starts at.
MINRESOLUTION_API void MinResolution_Limit(int* width, int* height);

#endif
