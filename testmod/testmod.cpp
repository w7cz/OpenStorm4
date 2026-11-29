#include <windows.h>

extern "C" __declspec(dllexport) int __cdecl TestEntry()
{
    return 42;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID)
{
    return TRUE;
}
