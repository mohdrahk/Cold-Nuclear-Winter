// The updater's network and file work (docs/LAUNCHER.md, step 5): ask the release API for the
// latest release, download the fixed-name zip and SHA256SUMS, verify, and swap the install folder
// except what the player owns, with a rollback if any step fails. The decisions live in
// update_logic.h, which has no network and no file changes.
//
// The swap (docs/RELEASE.md, "Updater"):
//   <install>/.update/ColdWinter.zip   the download, checked against Content-Length and SHA256SUMS
//   <install>/.update/new/             the unpacked zip
//   <install>/.update/backup/          each replaced file, moved aside by rename
//   <install>/.update/journal.txt      "step <had old 0|1> <path>" per file before it moves, then "commit"
// A failure moves every file back. A start that finds a journal without "commit" (a crash or power
// loss during the swap) rolls back the same way; one with "commit" only deletes .update.

#pragma once

#include <filesystem>
#include <string>
#include <vector>

#ifndef CW_VERSION
#define CW_VERSION "0.2.0"
#endif

namespace cw::host
{
    // The version this executable reports; releases are tagged v<major>.<minor>.<patch>.
    // CW_VERSION is overridden only by the updater test (tests/updater).
    inline constexpr const char *kVersion = CW_VERSION;
    // The release asset every platform's build looks for, and its hash list.
    inline constexpr const char *kUpdateZipName = "ColdWinter.zip";
    inline constexpr const char *kUpdateSumsName = "SHA256SUMS";
    // The executable a finished update restarts.
    inline constexpr const char *kExeName = "coldwinter.exe";
    // Where releases live (the owner, 2026-11-24): a public repository that holds only the
    // builds, since the game's own repository is private and its releases need a token. The
    // updater reads <this>/releases/latest; --update-api still overrides it (the tests).
    inline constexpr const char *kDefaultUpdateApi = "https://api.github.com/repos/mohdrahk/Cold-Nuclear-Winter";

    struct UpdateCheck
    {
        bool ok = false;      // the API answered and parsed
        bool available = false;
        std::string tag;      // the latest tag, as given
        std::string url;      // the zip to download when available
        std::string sumsUrl;  // SHA256SUMS of the same release, empty if it has none
        std::string error;    // why ok is false
    };

    // GET <apiBase>/releases/latest and apply chooseUpdate with kVersion. allowInsecure exists for
    // a local test server; releases use https.
    UpdateCheck checkForUpdate(const std::string &apiBase, bool allowInsecure);

    // Downloads and verifies check.url against check.sumsUrl, then swaps the safe entries into
    // installDir (refusing what isSafeToReplace rejects). Returns the number of files replaced, or
    // -1 with error set; after -1 the install folder is as it was.
    int applyUpdate(const UpdateCheck &check, const std::filesystem::path &installDir, std::string &error);

    struct UpdateRecovery
    {
        std::string message;          // empty when there was nothing to do
        bool rolledBack = false;      // an interrupted swap was undone
        bool restoredRunningExe = false; // ...and it moved this process's own image back
        bool ok = true;               // false if a file could not be moved back
    };
    // Rolls back an interrupted swap or deletes a finished one's leftovers.
    UpdateRecovery recoverUpdate(const std::filesystem::path &installDir);

    // This process's executable.
    std::filesystem::path executablePath();

    // The command-line updater shared by coldwinter.exe and the test program.
    struct UpdateCommand
    {
        std::string api;              // --update-api
        std::filesystem::path dir;    // --update-dir (default: beside the exe)
        bool check = false;           // --update-check
        bool apply = false;           // --update-apply
        bool allowHttp = false;       // --update-allow-http
        bool restart = false;         // --update-restart: start the new exe once installed
    };
    int runUpdateCommand(const UpdateCommand &command, const std::filesystem::path &exeDir);

    // Called at every start, before anything else: waits for the process that started this one
    // (--update-finished <pid>), then runs recoverUpdate. Returns true when this process must exit
    // because it restarted the restored old executable (with args) after a rollback.
    bool updateHousekeeping(const std::filesystem::path &exeDir, unsigned long waitPid,
                            const std::vector<std::string> &args);
}
