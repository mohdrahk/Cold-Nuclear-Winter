// A stand-in for coldwinter.exe in the updater test (tests/updater/test_updater_e2e.py). It runs
// the same updater code and the same start-up steps as the game (src/host/main.cpp), and instead
// of starting the game it appends "started <version>" to the file named by CW_UPDATE_TEST_LOG.
// Built twice, as 0.1.1 (the installed version) and 0.2.0 (the release), by CMakeLists.txt.

#include "updater.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

int main(int argc, char **argv)
{
    cw::host::UpdateCommand command;
    unsigned long finishedPid = 0;
    std::vector<std::string> passThrough;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        const auto value = [&]() -> std::string
        {
            if (i + 1 >= argc)
            {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--version")
        {
            std::printf("Cold Winter PC port %s\n", cw::host::kVersion);
            return 0;
        }
        else if (a == "--update-check")
            command.check = true;
        else if (a == "--update-apply")
            command.apply = true;
        else if (a == "--update-api")
            command.api = value();
        else if (a == "--update-dir")
            command.dir = value();
        else if (a == "--update-allow-http")
            command.allowHttp = true;
        else if (a == "--update-restart")
            command.restart = true;
        else if (a == "--update-finished")
            finishedPid = std::strtoul(value().c_str(), nullptr, 10);
        else
            passThrough.push_back(a);
    }

    const std::filesystem::path exeDir = cw::host::executablePath().parent_path();
    if (cw::host::updateHousekeeping(exeDir, finishedPid, passThrough))
        return 0;
    if (command.check || command.apply)
        return cw::host::runUpdateCommand(command, exeDir);

    if (const char *log = std::getenv("CW_UPDATE_TEST_LOG"))
        if (std::FILE *f = std::fopen(log, "a"))
        {
            std::fprintf(f, "started %s finished_pid=%lu\n", cw::host::kVersion, finishedPid);
            std::fclose(f);
        }
    return 0;
}
