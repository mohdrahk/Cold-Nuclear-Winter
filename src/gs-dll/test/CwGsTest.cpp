// cw-gs load/open/close test: the 30-line check from docs/PCSX2_GS.md package G0.
// Build with clang-cl (see ../../README.md), run with cw-gs.dll and PCSX2's resources beside it.
#include <windows.h>
#include <cstdio>

typedef int (*CwgsOpen)(void*, float, int);
typedef void (*CwgsClose)();

int main()
{
	WNDCLASSEXW wc = {sizeof(wc)};
	wc.lpfnWndProc = DefWindowProcW;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.lpszClassName = L"CwGsTest";
	RegisterClassExW(&wc);
	HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"cw-gs test", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
		CW_USEDEFAULT, CW_USEDEFAULT, 640, 480, nullptr, nullptr, wc.hInstance, nullptr);
	if (!hwnd)
	{
		std::printf("window failed: %lu\n", GetLastError());
		return 1;
	}
	HMODULE dll = LoadLibraryW(L"cw-gs.dll");
	if (!dll)
	{
		std::printf("load failed: %lu\n", GetLastError());
		return 1;
	}
	auto open = reinterpret_cast<CwgsOpen>(GetProcAddress(dll, "cwgs_open"));
	auto close = reinterpret_cast<CwgsClose>(GetProcAddress(dll, "cwgs_close"));
	if (!open || !close)
	{
		std::printf("cwgs_open/cwgs_close missing\n");
		return 1;
	}
	const int opened = open(hwnd, 1.0f, 1);
	std::printf("cwgs_open -> %d\n", opened);
	Sleep(2000);
	close();
	std::printf("cwgs_close done\n");
	FreeLibrary(dll);
	DestroyWindow(hwnd);
	return opened ? 0 : 1;
}
