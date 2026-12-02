#pragma once

#include <windows.h>

#ifdef WINVFX_HOOK_EXPORTS
#define WINVFX_HOOK_API extern "C" __declspec(dllexport)
#else
#define WINVFX_HOOK_API extern "C" __declspec(dllimport)
#endif

WINVFX_HOOK_API BOOL WINAPI WinVfxHook_Install(HWND hostHwnd, UINT wmHookShow, UINT wmSetCloak);
WINVFX_HOOK_API void WINAPI WinVfxHook_Uninstall();
WINVFX_HOOK_API void WINAPI WinVfxHook_SetEnabled(BOOL enabled);
