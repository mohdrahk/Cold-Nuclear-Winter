// See first_start_ui.h. windows.h stays in this file: its macros clash with ps2_runtime.h.

#include "first_start_ui.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <regex>

#if defined(_WIN32)
#include <windows.h>

#include <atomic>
#include <mutex>
#include <thread>
#endif

namespace cw::host
{
    BuildProgress parseBuildLine(const std::string &line)
    {
        // Compile steps, which first_start.ps1 relays from ninja's "[n/m] ..." status lines.
        static const std::regex compile(R"(^\[compile\] (\d+)/(\d+))");
        // Stages: "[  21.3 s] recompiled: 20851 cpp files, ..."
        static const std::regex stage(R"(^\[\s*[0-9.]+ s\] (.*)$)");
        std::smatch m;
        BuildProgress out;
        if (std::regex_search(line, m, compile))
        {
            const double done = std::stod(m[1].str());
            const double total = std::stod(m[2].str());
            if (total > 0)
            {
                out.fraction = 0.24 + 0.73 * (done / total);
                out.stage = "Compiling the game code (" + m[1].str() + " of " + m[2].str() + ")";
            }
            return out;
        }
        if (!std::regex_search(line, m, stage))
            return out;
        const std::string what = m[1].str();
        const auto starts = [&](const char *prefix) { return what.rfind(prefix, 0) == 0; };
        if (starts("netgame linked"))
            out = {0.02, "Translating the game's code to C++"};
        else if (starts("recompiled"))
            out = {0.18, "Preparing the VU programs"};
        else if (starts("VU programs"))
            out = {0.22, "Preparing the compile"};
        else if (starts("ninja file"))
            out = {0.24, "Compiling the game code"};
        else if (starts("game.dll linked"))
            out = {0.98, "Finishing"};
        else if (starts("release laid out"))
            out = {1.0, "Done"};
        return out;
    }

#if defined(_WIN32)
    namespace
    {
        struct Shared
        {
            std::mutex lock;
            double fraction = 0.0;
            std::string stage = "Reading the game executable";
            std::string lastLine;
        };

        struct Window
        {
            Shared *shared = nullptr;
            HANDLE job = nullptr;
            std::atomic<bool> *cancelled = nullptr;
            DWORD started = 0;
            HFONT title = nullptr;
            HFONT body = nullptr;
        };

        constexpr UINT kDone = WM_APP + 1;
        constexpr int kWidth = 560;
        constexpr int kHeight = 210;

        std::wstring widen(const std::string &text)
        {
            if (text.empty())
                return {};
            const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            std::wstring out(static_cast<size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
            return out;
        }

        void paint(HWND hwnd, Window &w)
        {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT client;
            GetClientRect(hwnd, &client);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bitmap = CreateCompatibleBitmap(dc, client.right, client.bottom);
            HGDIOBJ oldBitmap = SelectObject(mem, bitmap);
            FillRect(mem, &client, reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
            SetBkMode(mem, TRANSPARENT);
            SetTextColor(mem, GetSysColor(COLOR_WINDOWTEXT));

            double fraction;
            std::string stage;
            {
                std::lock_guard<std::mutex> guard(w.shared->lock);
                fraction = w.shared->fraction;
                stage = w.shared->stage;
            }
            const DWORD seconds = (GetTickCount() - w.started) / 1000;

            HGDIOBJ oldFont = SelectObject(mem, w.title);
            RECT r = {24, 18, client.right - 24, 50};
            DrawTextW(mem, L"Building the game code from your disc", -1, &r, DT_LEFT | DT_SINGLELINE);
            SelectObject(mem, w.body);
            r = {24, 52, client.right - 24, 92};
            DrawTextW(mem,
                      L"This happens once, on the first start, and takes a few minutes. "
                      L"The game starts by itself when it is done.",
                      -1, &r, DT_LEFT | DT_WORDBREAK);

            const RECT bar = {24, 104, client.right - 24, 126};
            HBRUSH frame = CreateSolidBrush(RGB(160, 160, 160));
            FrameRect(mem, &bar, frame);
            DeleteObject(frame);
            RECT fill = {bar.left + 2, bar.top + 2, bar.left + 2, bar.bottom - 2};
            fill.right = fill.left + static_cast<LONG>((bar.right - bar.left - 4) * (fraction < 0 ? 0 : fraction > 1 ? 1 : fraction));
            HBRUSH accent = CreateSolidBrush(RGB(48, 112, 200));
            FillRect(mem, &fill, accent);
            DeleteObject(accent);

            wchar_t status[512];
            std::swprintf(status, 512, L"%ls    %d%%    %lu:%02lu", widen(stage).c_str(),
                          static_cast<int>(fraction * 100 + 0.5), seconds / 60, seconds % 60);
            r = {24, 136, client.right - 24, 160};
            DrawTextW(mem, status, -1, &r, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);

            SelectObject(mem, oldFont);
            BitBlt(dc, 0, 0, client.right, client.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, oldBitmap);
            DeleteObject(bitmap);
            DeleteDC(mem);
            EndPaint(hwnd, &ps);
        }

        LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
        {
            auto *w = reinterpret_cast<Window *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            switch (message)
            {
            case WM_CREATE:
                SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                                  reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW *>(lParam)->lpCreateParams));
                SetTimer(hwnd, 1, 250, nullptr);
                return 0;
            case WM_TIMER:
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT:
                if (w)
                    paint(hwnd, *w);
                return 0;
            case WM_CLOSE:
                if (MessageBoxW(hwnd,
                                L"Stop building the game code?\n\nThe game cannot start until the build has "
                                L"finished once. The next start begins it again.",
                                L"Cold Winter", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES)
                {
                    w->cancelled->store(true);
                    TerminateJobObject(w->job, 1);
                }
                return 0;
            case kDone:
                KillTimer(hwnd, 1);
                DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            default:
                return DefWindowProcW(hwnd, message, wParam, lParam);
            }
        }
    }

    int runBuilderWithProgress(const std::string &commandLine, const std::filesystem::path &logPath)
    {
        std::ofstream log(logPath, std::ios::binary);

        SECURITY_ATTRIBUTES inherit = {sizeof inherit, nullptr, TRUE};
        HANDLE readPipe = nullptr, writePipe = nullptr;
        if (!CreatePipe(&readPipe, &writePipe, &inherit, 0))
            return -1;
        SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
        HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0,
                                 nullptr);

        // Every process the builder starts (PowerShell, the recompiler, ninja, clang) joins this
        // job, so closing the window or the exe stops all of them.
        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);

        STARTUPINFOA si = {};
        si.cb = sizeof si;
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = nul;
        si.hStdOutput = writePipe;
        si.hStdError = writePipe;
        PROCESS_INFORMATION pi = {};
        std::string mutableLine = commandLine;
        const BOOL started = CreateProcessA(nullptr, mutableLine.data(), nullptr, nullptr, TRUE,
                                            CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        CloseHandle(writePipe);
        if (nul != INVALID_HANDLE_VALUE)
            CloseHandle(nul);
        if (!started)
        {
            CloseHandle(readPipe);
            CloseHandle(job);
            std::fprintf(stderr, "[first-start] cannot start the builder (error %lu)\n", GetLastError());
            return -1;
        }
        AssignProcessToJobObject(job, pi.hProcess);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);

        Shared shared;
        std::atomic<bool> cancelled{false};
        std::atomic<HWND> window{nullptr};
        DWORD exitCode = 1;

        std::thread reader([&]
        {
            std::string pending;
            char buffer[4096];
            DWORD got = 0;
            const auto line = [&](std::string text)
            {
                if (!text.empty() && text.back() == '\r')
                    text.pop_back();
                log << text << "\n";
                log.flush();
                std::fprintf(stderr, "%s\n", text.c_str());
                const BuildProgress progress = parseBuildLine(text);
                std::lock_guard<std::mutex> guard(shared.lock);
                if (progress.fraction >= 0)
                {
                    shared.fraction = progress.fraction;
                    shared.stage = progress.stage;
                }
                shared.lastLine = text;
            };
            while (ReadFile(readPipe, buffer, sizeof buffer, &got, nullptr) && got)
            {
                pending.append(buffer, got);
                size_t eol;
                while ((eol = pending.find('\n')) != std::string::npos)
                {
                    line(pending.substr(0, eol));
                    pending.erase(0, eol + 1);
                }
            }
            if (!pending.empty())
                line(pending);
            WaitForSingleObject(pi.hProcess, INFINITE);
            GetExitCodeProcess(pi.hProcess, &exitCode);
            // The window may not exist yet; the loop below checks this flag after creating it.
            if (HWND hwnd = window.load())
                PostMessageW(hwnd, kDone, 0, 0);
        });

        Window w;
        w.shared = &shared;
        w.job = job;
        w.cancelled = &cancelled;
        w.started = GetTickCount();
        w.title = CreateFontW(-22, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                              L"Segoe UI");
        w.body = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                             L"Segoe UI");

        WNDCLASSW wc = {};
        wc.lpfnWndProc = windowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
        wc.lpszClassName = L"ColdWinterFirstStart";
        RegisterClassW(&wc);
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        RECT frame = {0, 0, kWidth, kHeight};
        AdjustWindowRect(&frame, style, FALSE);
        const int width = frame.right - frame.left, height = frame.bottom - frame.top;
        HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Cold Winter: first start", style,
                                    (GetSystemMetrics(SM_CXSCREEN) - width) / 2,
                                    (GetSystemMetrics(SM_CYSCREEN) - height) / 2, width, height, nullptr, nullptr,
                                    wc.hInstance, &w);
        if (hwnd)
        {
            window.store(hwnd);
            ShowWindow(hwnd, SW_SHOWNORMAL);
            SetForegroundWindow(hwnd);
            std::fprintf(stderr, "[first-start] progress window open\n");
            // The builder may have ended before the window existed.
            if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0)
                PostMessageW(hwnd, kDone, 0, 0);
            MSG msg;
            while (GetMessageW(&msg, nullptr, 0, 0) > 0)
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        else
            std::fprintf(stderr, "[first-start] no progress window (error %lu); the output stays on the console\n",
                         GetLastError());
        reader.join();
        window.store(nullptr);
        CloseHandle(readPipe);
        CloseHandle(pi.hProcess);
        CloseHandle(job);
        DeleteObject(w.title);
        DeleteObject(w.body);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        if (cancelled.load())
        {
            std::fprintf(stderr, "[first-start] cancelled\n");
            return -1;
        }
        return static_cast<int>(exitCode);
    }

    void showError(const std::string &title, const std::string &message)
    {
        std::fprintf(stderr, "coldwinter: %s\n", message.c_str());
        std::fflush(stderr);
        // Automated runs (tests, sweeps) must not leave a box waiting on someone's screen.
        const char *noDialogs = std::getenv("CW_NO_DIALOGS");
        if (noDialogs && *noDialogs == '1')
            return;
        MessageBoxW(nullptr, widen(message).c_str(), widen(title).c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    }
#else
    int runBuilderWithProgress(const std::string &commandLine, const std::filesystem::path &)
    {
        std::fflush(stderr);
        const int status = std::system(commandLine.c_str());
        return status == 0 ? 0 : 1;
    }

    void showError(const std::string &, const std::string &message)
    {
        std::fprintf(stderr, "coldwinter: %s\n", message.c_str());
    }
#endif
}
