// Test-only process that loads one DLL path and waits for a line on stdin. The R70
// test uses it to hold a scratch copy named FusionTsf.dll while it reads the
// installer's process/module detector. It never registers or starts Fusion.
#include <windows.h>

#include <iostream>
#include <string>

int wmain(int argc, wchar_t *argv[]) {
  if (argc != 2) {
    std::wcerr << L"usage: r70_holder <dll-path>\n";
    return 2;
  }
  HMODULE module = LoadLibraryW(argv[1]);
  if (!module) {
    std::wcerr << L"LoadLibraryW failed: " << GetLastError() << L"\n";
    return 3;
  }
  std::wcout << L"loaded=" << argv[1] << std::endl;
  std::wstring line;
  std::getline(std::wcin, line);
  FreeLibrary(module);
  return 0;
}
