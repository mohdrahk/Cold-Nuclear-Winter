#include "updater.h"

#include "game_stamp.h"
#include "update_logic.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <winhttp.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace cw::host
{
    namespace
    {
        constexpr const char *kWorkDir = ".update";

        std::string lowerCase(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }

        // A test hook: CW_UPDATE_FAIL_AFTER=N makes the swap fail after N files (a disk write
        // failing part way); CW_UPDATE_CRASH_AFTER=N ends the process there with no rollback (a
        // crash or power loss). Unset, both are -1.
        int envCount(const char *name)
        {
            const char *text = std::getenv(name);
            return text != nullptr && *text != '\0' ? std::atoi(text) : -1;
        }

#if defined(_WIN32)
        std::wstring widen(const std::string &text)
        {
            if (text.empty())
                return {};
            const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
            std::wstring wide(static_cast<size_t>(size), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), wide.data(), size);
            return wide;
        }

        struct NetHandle
        {
            HINTERNET h = nullptr;
            ~NetHandle()
            {
                if (h)
                    WinHttpCloseHandle(h);
            }
        };

        // GET url into *body (at most maxBody bytes) or toFile. Follows redirects, which GitHub
        // uses for asset downloads. Fails if the connection drops or the server sends fewer bytes
        // than its Content-Length says.
        bool httpGet(const std::string &url, std::string *body, const fs::path &toFile, std::string &error,
                     size_t maxBody = 1u << 20)
        {
            URL_COMPONENTS parts{};
            parts.dwStructSize = sizeof(parts);
            parts.dwSchemeLength = static_cast<DWORD>(-1);
            parts.dwHostNameLength = static_cast<DWORD>(-1);
            parts.dwUrlPathLength = static_cast<DWORD>(-1);
            parts.dwExtraInfoLength = static_cast<DWORD>(-1);
            const std::wstring wideUrl = widen(url);
            if (!WinHttpCrackUrl(wideUrl.c_str(), 0, 0, &parts))
            {
                error = "cannot parse the url " + url;
                return false;
            }
            const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
            std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
            if (parts.dwExtraInfoLength != 0 && parts.lpszExtraInfo != nullptr)
                path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
            const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;

            NetHandle session{WinHttpOpen(L"ColdWinterUpdater/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
            if (!session.h)
            {
                error = "WinHttpOpen failed";
                return false;
            }
            DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
            WinHttpSetOption(session.h, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects));
            WinHttpSetTimeouts(session.h, 15000, 15000, 15000, 30000);
            NetHandle connect{WinHttpConnect(session.h, host.c_str(), parts.nPort, 0)};
            NetHandle request{connect.h ? WinHttpOpenRequest(connect.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                             WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0)
                                        : nullptr};
            if (!request.h)
            {
                error = "cannot open a request to " + url;
                return false;
            }
            if (!WinHttpSendRequest(request.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
                !WinHttpReceiveResponse(request.h, nullptr))
            {
                error = "cannot reach " + url + " (error " + std::to_string(GetLastError()) + ")";
                return false;
            }
            DWORD status = 0, size = sizeof(status);
            if (!WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                     WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) ||
                status != 200)
            {
                error = "http status " + std::to_string(status) + " for " + url;
                return false;
            }
            unsigned long long expected = 0;
            bool haveLength = false;
            {
                wchar_t text[32] = {};
                DWORD textSize = sizeof(text);
                if (WinHttpQueryHeaders(request.h, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, text,
                                        &textSize, WINHTTP_NO_HEADER_INDEX))
                {
                    expected = std::wcstoull(text, nullptr, 10);
                    haveLength = true;
                }
            }
            const bool toDisk = !toFile.empty();
            std::ofstream file;
            if (toDisk)
            {
                file.open(toFile, std::ios::binary | std::ios::trunc);
                if (!file)
                {
                    error = "cannot write " + toFile.string();
                    return false;
                }
            }
            if (body)
                body->clear();
            unsigned long long received = 0;
            std::string chunk;
            for (;;)
            {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request.h, &available))
                {
                    error = "the download was cut off after " + std::to_string(received) + " bytes (error " +
                            std::to_string(GetLastError()) + ")";
                    return false;
                }
                if (available == 0)
                    break;
                chunk.resize(available);
                DWORD read = 0;
                if (!WinHttpReadData(request.h, chunk.data(), available, &read))
                {
                    error = "the download was cut off after " + std::to_string(received) + " bytes (error " +
                            std::to_string(GetLastError()) + ")";
                    return false;
                }
                if (read == 0)
                    break;
                received += read;
                if (body)
                {
                    if (body->size() + read > maxBody)
                    {
                        error = "the reply from " + url + " is too large";
                        return false;
                    }
                    body->append(chunk.data(), read);
                }
                if (toDisk && !file.write(chunk.data(), static_cast<std::streamsize>(read)))
                {
                    error = "cannot write " + toFile.string();
                    return false;
                }
            }
            if (haveLength && received != expected)
            {
                error = "the download is incomplete: " + std::to_string(received) + " of " + std::to_string(expected) +
                        " bytes";
                return false;
            }
            if (toDisk)
            {
                file.close();
                if (!file)
                {
                    error = "cannot write " + toFile.string();
                    return false;
                }
            }
            return true;
        }

        std::wstring quoted(const fs::path &path)
        {
            return L"\"" + path.wstring() + L"\"";
        }

        // Starts commandLine; waits for it if exitCode is given.
        bool startProcess(std::wstring commandLine, DWORD *exitCode)
        {
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            PROCESS_INFORMATION info{};
            if (!CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE,
                                exitCode ? CREATE_NO_WINDOW : 0, nullptr, nullptr, &startup, &info))
                return false;
            if (exitCode)
            {
                WaitForSingleObject(info.hProcess, INFINITE);
                GetExitCodeProcess(info.hProcess, exitCode);
            }
            CloseHandle(info.hThread);
            CloseHandle(info.hProcess);
            return true;
        }

        bool extractZip(const fs::path &zip, const fs::path &folder, std::string &error)
        {
            // Windows' own tar.exe (10 and later) understands zip; named by full path so another
            // tar on PATH (Git's, which does not) is never used.
            wchar_t system[MAX_PATH] = {};
            const UINT n = GetSystemDirectoryW(system, MAX_PATH);
            const fs::path tar = (n > 0 && n < MAX_PATH) ? fs::path(system) / L"tar.exe" : fs::path(L"tar.exe");
            DWORD code = 1;
            if (!startProcess(quoted(tar) + L" -xf " + quoted(zip) + L" -C " + quoted(folder), &code) || code != 0)
            {
                error = "tar could not extract the update";
                return false;
            }
            return true;
        }

        void waitForProcess(unsigned long pid, DWORD milliseconds)
        {
            HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
            if (process)
            {
                WaitForSingleObject(process, milliseconds);
                CloseHandle(process);
            }
        }

        unsigned long currentProcessId()
        {
            return GetCurrentProcessId();
        }

        bool restartInto(const fs::path &exe, const std::vector<std::string> &args)
        {
            std::wstring line = quoted(exe);
            for (const std::string &arg : args)
                line += L" \"" + widen(arg) + L"\"";
            return startProcess(line, nullptr);
        }
#endif

        void listFiles(const fs::path &root, std::vector<std::string> &out)
        {
            std::error_code error;
            for (const auto &entry : fs::recursive_directory_iterator(root, error))
                if (entry.is_regular_file())
                    out.push_back(fs::relative(entry.path(), root).generic_string());
            std::sort(out.begin(), out.end());
        }

        struct Step
        {
            bool hadOld = false;
            std::string path;
        };

        struct Journal
        {
            bool present = false;
            bool committed = false;
            std::vector<Step> steps;
        };

        Journal readJournal(const fs::path &file)
        {
            Journal journal;
            std::ifstream in(file);
            if (!in)
                return journal;
            journal.present = true;
            std::string line;
            while (std::getline(in, line))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                if (line == "commit")
                    journal.committed = true;
                else if (line.size() > 7 && line.compare(0, 5, "step ") == 0 && line[6] == ' ')
                    journal.steps.push_back({line[5] == '1', line.substr(7)});
            }
            return journal;
        }

        void journalLine(std::ofstream &out, const std::string &line)
        {
            out << line << '\n';
            out.flush();
        }

        // Undoes the steps, last first. Each step moved the old file (if any) to backup/<path> and
        // then the new one in from new/<path>; either move may not have happened. A new file is
        // moved to discard/ rather than deleted, because it may be this process's own image.
        bool rollback(const fs::path &install, const std::vector<Step> &steps, std::string &problems,
                      bool &restoredRunningExe)
        {
            const fs::path work = install / kWorkDir;
            const fs::path running = executablePath();
            bool ok = true;
            for (auto it = steps.rbegin(); it != steps.rend(); ++it)
            {
                const fs::path target = install / fs::path(it->path);
                const fs::path backup = work / "backup" / fs::path(it->path);
                std::error_code ec;
                const bool haveBackup = fs::exists(backup, ec);
                if ((haveBackup || !it->hadOld) && fs::exists(target, ec))
                {
                    std::error_code same;
                    if (!running.empty() && fs::equivalent(target, running, same) && !same)
                        restoredRunningExe = true;
                    const fs::path discard = work / "discard" / fs::path(it->path);
                    fs::create_directories(discard.parent_path(), ec);
                    fs::remove(discard, ec);
                    fs::rename(target, discard, ec);
                    if (ec)
                    {
                        problems += " cannot move " + target.string() + " away (" + ec.message() + ");";
                        ok = false;
                        continue;
                    }
                }
                if (haveBackup)
                {
                    fs::rename(backup, target, ec);
                    if (ec)
                    {
                        problems += " cannot restore " + target.string() + " (" + ec.message() + ");";
                        ok = false;
                    }
                }
                else if (!it->hadOld)
                {
                    // Folders the update created for a new file go again if they are empty.
                    for (fs::path dir = target.parent_path(); dir != install && dir.has_relative_path();
                         dir = dir.parent_path())
                        if (!fs::is_empty(dir, ec) || !fs::remove(dir, ec))
                            break;
                }
            }
            return ok;
        }

        // Deletes .update; what cannot go yet (an image still running) goes on a later start.
        void removeWorkDir(const fs::path &work)
        {
            std::error_code ec;
            fs::remove(work / "journal.txt", ec);
            fs::remove_all(work, ec);
            if (!fs::exists(work, ec))
                return;
            std::vector<fs::path> files;
            for (const auto &entry : fs::recursive_directory_iterator(work, ec))
                files.push_back(entry.path());
            for (auto it = files.rbegin(); it != files.rend(); ++it)
                fs::remove(*it, ec);
            fs::remove(work, ec);
        }
    }

    fs::path executablePath()
    {
#if defined(_WIN32)
        wchar_t buffer[MAX_PATH] = {};
        const DWORD n = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
        if (n > 0 && n < MAX_PATH)
            return fs::path(buffer);
        return {};
#else
        std::error_code ec;
        return fs::read_symlink("/proc/self/exe", ec);
#endif
    }

    UpdateCheck checkForUpdate(const std::string &apiBase, bool allowInsecure)
    {
        UpdateCheck result;
#if defined(_WIN32)
        std::string body, error;
        if (!httpGet(apiBase + "/releases/latest", &body, {}, error))
        {
            result.error = error;
            return result;
        }
        const auto release = parseLatestRelease(body);
        if (!release)
        {
            result.error = "the release JSON was not understood";
            return result;
        }
        result.ok = true;
        result.tag = release->tag;
        result.url = chooseUpdate(*release, kVersion, kUpdateZipName, allowInsecure).value_or("");
        result.sumsUrl = findAssetUrl(*release, kUpdateSumsName, allowInsecure).value_or("");
        result.available = !result.url.empty();
        return result;
#else
        (void)apiBase;
        (void)allowInsecure;
        result.error = "the updater is Windows only for now";
        return result;
#endif
    }

    UpdateRecovery recoverUpdate(const fs::path &install)
    {
        UpdateRecovery result;
        const fs::path work = install / kWorkDir;
        std::error_code ec;
        if (!fs::exists(work, ec))
            return result;
        const Journal journal = readJournal(work / "journal.txt");
        if (journal.present && !journal.committed)
        {
            std::string problems;
            result.rolledBack = true;
            result.ok = rollback(install, journal.steps, problems, result.restoredRunningExe);
            if (!result.ok)
            {
                // Keep the journal and the backups: the next start tries again.
                result.message = "an interrupted update could not be fully rolled back:" + problems;
                return result;
            }
            result.message = "an interrupted update was rolled back (" + std::to_string(journal.steps.size()) +
                             " files)";
        }
        removeWorkDir(work);
        return result;
    }

    int applyUpdate(const UpdateCheck &check, const fs::path &install, std::string &error)
    {
#if defined(_WIN32)
        if (check.url.empty())
        {
            error = "there is no update to install";
            return -1;
        }
        if (check.sumsUrl.empty())
        {
            error = "the release has no SHA256SUMS; an unverified update is not installed";
            return -1;
        }
        const UpdateRecovery earlier = recoverUpdate(install);
        if (!earlier.message.empty())
            std::fprintf(stderr, "[update] %s\n", earlier.message.c_str());
        if (!earlier.ok)
        {
            error = "an earlier update is still half installed";
            return -1;
        }
        const fs::path work = install / kWorkDir;
        std::error_code ec;
        fs::remove_all(work, ec);
        fs::create_directories(work / "new", ec);
        if (ec)
        {
            error = "cannot create " + work.string() + " (" + ec.message() + ")";
            return -1;
        }
        const auto fail = [&](const std::string &why)
        {
            error = why;
            removeWorkDir(work);
            return -1;
        };

        std::string sums, netError;
        if (!httpGet(check.sumsUrl, &sums, {}, netError, 64u * 1024u))
            return fail("SHA256SUMS: " + netError);
        const auto wanted = findSha256(sums, kUpdateZipName);
        if (!wanted)
            return fail(std::string("SHA256SUMS lists no hash for ") + kUpdateZipName);
        const fs::path zip = work / kUpdateZipName;
        if (!httpGet(check.url, nullptr, zip, netError))
            return fail(netError);
        const auto got = sha256File(zip.string());
        if (!got || lowerCase(*got) != *wanted)
            return fail("the download's SHA-256 " + got.value_or("(unreadable)") + " does not match SHA256SUMS " +
                        *wanted);
        std::string extractError;
        if (!extractZip(zip, work / "new", extractError))
            return fail(extractError);

        std::vector<std::string> entries, refused;
        listFiles(work / "new", entries);
        const std::vector<std::string> planned = planReplace(entries, &refused);
        for (const std::string &path : refused)
            std::fprintf(stderr, "[update] left alone: %s\n", path.c_str());
        if (planned.empty())
            return fail("the update has no files to install");

        std::ofstream journal(work / "journal.txt", std::ios::trunc);
        if (!journal)
            return fail("cannot write " + (work / "journal.txt").string());
        journalLine(journal, "begin");
        const int failAfter = envCount("CW_UPDATE_FAIL_AFTER");
        const int crashAfter = envCount("CW_UPDATE_CRASH_AFTER");
        std::vector<Step> steps;
        std::string swapError;
        int done = 0;
        for (const std::string &path : planned)
        {
            if (done == failAfter)
            {
                swapError = "the swap failed after " + std::to_string(done) + " files (CW_UPDATE_FAIL_AFTER)";
                break;
            }
            if (done == crashAfter)
            {
                std::fflush(nullptr);
                std::_Exit(3);
            }
            const fs::path target = install / fs::path(path);
            const fs::path from = work / "new" / fs::path(path);
            const fs::path backup = work / "backup" / fs::path(path);
            const bool hadOld = fs::exists(target, ec);
            journalLine(journal, std::string("step ") + (hadOld ? "1 " : "0 ") + path);
            steps.push_back({hadOld, path});
            if (hadOld)
            {
                fs::create_directories(backup.parent_path(), ec);
                // Rename works on the running executable too, which cannot be overwritten.
                fs::rename(target, backup, ec);
                if (ec)
                {
                    swapError = "cannot move " + target.string() + " aside (" + ec.message() + ")";
                    break;
                }
            }
            fs::create_directories(target.parent_path(), ec);
            fs::rename(from, target, ec);
            if (ec)
            {
                swapError = "cannot write " + target.string() + " (" + ec.message() + ")";
                break;
            }
            ++done;
        }
        if (!swapError.empty())
        {
            journal.close();
            std::string problems;
            bool restoredRunning = false;
            if (rollback(install, steps, problems, restoredRunning))
            {
                removeWorkDir(work);
                error = swapError + "; the old version was restored";
            }
            else
            {
                error = swapError + "; the rollback is incomplete, the next start tries again:" + problems;
            }
            return -1;
        }
        journalLine(journal, "commit");
        journal.close();
        return done;
#else
        (void)check;
        (void)install;
        error = "the updater is Windows only for now";
        return -1;
#endif
    }

    int runUpdateCommand(const UpdateCommand &command, const fs::path &exeDir)
    {
        if (command.api.empty())
        {
            std::fprintf(stderr, "[update] --update-check/--update-apply need --update-api URL\n");
            return 2;
        }
        const UpdateCheck check = checkForUpdate(command.api, command.allowHttp);
        if (!check.ok)
        {
            std::fprintf(stderr, "[update] %s\n", check.error.c_str());
            return 1;
        }
        std::printf("[update] latest %s, this %s: %s\n", check.tag.c_str(), kVersion,
                    check.available ? "update available" : "up to date");
        if (!command.apply || !check.available)
            return 0;
        const fs::path dir = command.dir.empty() ? exeDir : command.dir;
        std::string error;
        const int installed = applyUpdate(check, dir, error);
        if (installed < 0)
        {
            std::fprintf(stderr, "[update] %s\n", error.c_str());
            return 1;
        }
        std::printf("[update] installed %d files into %s\n", installed, dir.string().c_str());
#if defined(_WIN32)
        if (command.restart)
        {
            const fs::path exe = dir / kExeName;
            if (!restartInto(exe, {"--update-finished", std::to_string(currentProcessId())}))
            {
                std::fprintf(stderr, "[update] installed, but cannot start %s\n", exe.string().c_str());
                return 1;
            }
            std::printf("[update] restarting into %s\n", exe.string().c_str());
        }
#endif
        std::fflush(stdout);
        return 0;
    }

    bool updateHousekeeping(const fs::path &exeDir, unsigned long waitPid, const std::vector<std::string> &args)
    {
#if defined(_WIN32)
        if (waitPid != 0)
            waitForProcess(waitPid, 30000);
#else
        (void)waitPid;
#endif
        const UpdateRecovery recovery = recoverUpdate(exeDir);
        if (!recovery.message.empty())
            std::fprintf(stderr, "[update] %s\n", recovery.message.c_str());
#if defined(_WIN32)
        if (recovery.restoredRunningExe)
        {
            // This image was the half-installed new one; the restored old one takes over.
            std::vector<std::string> restartArgs = args;
            restartArgs.push_back("--update-finished");
            restartArgs.push_back(std::to_string(currentProcessId()));
            const fs::path exe = exeDir / kExeName;
            if (restartInto(exe, restartArgs))
            {
                std::fprintf(stderr, "[update] restarting into the restored %s\n", exe.string().c_str());
                return true;
            }
            std::fprintf(stderr, "[update] cannot start the restored %s\n", exe.string().c_str());
        }
#else
        (void)args;
#endif
        return false;
    }
}
