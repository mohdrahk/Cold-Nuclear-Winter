// The update check at launch and the F10 overlay's "Updates" row (docs/RELEASE.md, "Updater").
// The check runs on its own thread so the game starts at once; installing also runs on its own
// thread, with the same code as --update-apply (updater.cpp), while the game keeps running. The
// new version takes over at the next start, whose housekeeping removes the update's leftovers.

#pragma once

#include <filesystem>
#include <string>

namespace cw::host
{
    enum class UpdateState
    {
        Off,          // check_for_updates is off (or this build cannot check)
        Checking,
        UpToDate,
        Available,    // tag() is the newer release
        Installing,
        Installed,    // restart to finish
        CheckFailed,  // message() says why
        InstallFailed // message() says why; the install folder is as it was
    };

    // Starts the check on a background thread (once). apiBase: the release API (kDefaultUpdateApi
    // or --update-api); allowHttp only for a local test server.
    void startUpdateCheck(const std::string &apiBase, bool allowHttp, const std::filesystem::path &installDir);
    // Installs the release the check found, on a background thread. Does nothing unless the state
    // is Available.
    void startUpdateInstall();

    UpdateState updateState();
    std::string updateTag();
    std::string updateMessage();
    // Seconds since the check found an update (negative before that), for a short notice.
    double secondsSinceUpdateFound();
    // The overlay's text for the state, such as "v0.3.0 available: Enter installs".
    std::string updateStatusText();
}
