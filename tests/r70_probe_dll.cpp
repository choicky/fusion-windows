// Test-only native module for the R70 detector regression. It has no product code,
// no registration entry points and no dependencies beyond the CRT; the test copies
// it into a scratch folder as FusionTsf.dll and loads it there.
#include <windows.h>

extern "C" __declspec(dllexport) int FusionR70Probe() { return 70; }

BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID) { return TRUE; }
