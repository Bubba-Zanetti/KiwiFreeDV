// Finds a DLL that comes with FreeDV. Part of KiwiSDR FreeDV, GPL-2.0-or-later.
#pragma once
#include <windows.h>
HMODULE loadFreeDVDll(const wchar_t* name);  // next to this program first, then an installed FreeDV; null if neither has it
