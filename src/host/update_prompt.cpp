#include "update_prompt.h"

#include "updater.h"

#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <mutex>
#include <thread>

namespace cw::host
{
    namespace
    {
        std::mutex g_mutex;
        UpdateState g_state = UpdateState::Off;
        UpdateCheck g_check;
        std::string g_message;
        std::filesystem::path g_installDir;
        bool g_started = false;
        std::chrono::steady_clock::time_point g_found{};
        bool g_hasFound = false;

        void set(UpdateState state, const std::string &message = {})
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_state = state;
            g_message = message;
            if (state == UpdateState::Available && !g_hasFound)
            {
                g_found = std::chrono::steady_clock::now();
                g_hasFound = true;
            }
        }
    }

    void startUpdateCheck(const std::string &apiBase, bool allowHttp, const std::filesystem::path &installDir)
    {
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (g_started)
                return;
            g_started = true;
            g_state = UpdateState::Checking;
            g_installDir = installDir;
        }
        std::thread([apiBase, allowHttp] {
            const UpdateCheck check = checkForUpdate(apiBase, allowHttp);
            if (!check.ok)
            {
                std::fprintf(stderr, "[update] check failed: %s\n", check.error.c_str());
                set(UpdateState::CheckFailed, check.error);
                return;
            }
            std::fprintf(stderr, "[update] latest %s, this %s: %s\n", check.tag.c_str(), kVersion,
                         check.available ? "update available (F10)" : "up to date");
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                g_check = check;
            }
            set(check.available ? UpdateState::Available : UpdateState::UpToDate);
            // Tests: CW_UPDATE_TEST_INSTALL=1 installs at once, as Enter on the Updates row does.
            if (check.available)
                if (const char *t = std::getenv("CW_UPDATE_TEST_INSTALL"); t && t[0] == '1')
                    startUpdateInstall();
        }).detach();
    }

    void startUpdateInstall()
    {
        UpdateCheck check;
        std::filesystem::path dir;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (g_state != UpdateState::Available)
                return;
            g_state = UpdateState::Installing;
            check = g_check;
            dir = g_installDir;
        }
        std::thread([check, dir] {
            std::string error;
            const int installed = applyUpdate(check, dir, error);
            if (installed < 0)
            {
                std::fprintf(stderr, "[update] install failed: %s\n", error.c_str());
                set(UpdateState::InstallFailed, error);
                return;
            }
            std::fprintf(stderr, "[update] installed %s (%d files); it starts next time\n", check.tag.c_str(), installed);
            set(UpdateState::Installed);
        }).detach();
    }

    UpdateState updateState()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return g_state;
    }

    std::string updateTag()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return g_check.tag;
    }

    std::string updateMessage()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        return g_message;
    }

    double secondsSinceUpdateFound()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_hasFound)
            return -1.0;
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_found).count();
    }

    std::string updateStatusText()
    {
        switch (updateState())
        {
        case UpdateState::Off: return "Off";
        case UpdateState::Checking: return "Checking...";
        case UpdateState::UpToDate: return std::string("Up to date (") + kVersion + ")";
        case UpdateState::Available: return updateTag() + " available: Enter installs";
        case UpdateState::Installing: return "Installing " + updateTag() + "...";
        case UpdateState::Installed: return updateTag() + " installed: restart the game";
        case UpdateState::CheckFailed: return "Could not check";
        case UpdateState::InstallFailed: return "Install failed: nothing changed";
        }
        return {};
    }
}
