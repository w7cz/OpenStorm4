// TLS holder: Windows allocates and frees this DLL's thread-local block for every thread.
// The host overwrites the in-memory template with the game's TLS data and points the
// game's _tls_index at this DLL's index.
#include <windows.h>

extern "C" {
__declspec(thread) unsigned char g_tlsBlock[65536] = { 1 };   // initialised -> 64 KiB raw template

__declspec(dllexport) void* TlsHolderBlock() { return g_tlsBlock; }
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
