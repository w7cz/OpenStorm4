// Tiny x64 "game" with NO CRT and NO normal imports.
// Our own PE loader in the host maps this file by hand, applies relocations,
// resolves the single import (ShimAdd) to a host function, and calls TestMain.
// Expected result: 42
extern "C" __declspec(dllimport) int __cdecl ShimAdd(int a, int b);

static int g_value = 40;
static int* volatile g_ptr = &g_value; // forces a base relocation entry

extern "C" int __cdecl TestMain()
{
    return ShimAdd(*g_ptr, 2);
}
