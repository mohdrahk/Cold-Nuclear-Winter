// src/host/settings.cpp: implementation of the TOML-like settings parser and formatter.
// Implements parseSettings, formatSettings, loadSettings, and saveSettings.

#include "settings.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace cw::host
{
namespace
{
    // Trim whitespace from both ends of a string.
    std::string trim(const std::string &s)
    {
        auto start = s.begin();
        while (start != s.end() && std::isspace(static_cast<unsigned char>(*start)))
            ++start;
        auto end = s.end();
        if (start == end)
            return "";
        do
        {
            --end;
        } while (std::distance(start, end) > 0 && std::isspace(static_cast<unsigned char>(*end)));
        return std::string(start, end + 1);
    }

    // Parse a boolean value. Returns true if parsed, false otherwise.
    bool parseBool(const std::string &val, bool &out)
    {
        if (val == "true")
        {
            out = true;
            return true;
        }
        if (val == "false")
        {
            out = false;
            return true;
        }
        return false;
    }

    // Parse an integer value. Returns true if parsed, false otherwise.
    bool parseInt(const std::string &val, int &out)
    {
        if (val.empty())
            return false;
        try
        {
            size_t pos = 0;
            out = std::stoi(val, &pos);
            if (pos != val.size())
                return false;
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    // Parse a float value. Returns true if parsed, false otherwise.
    bool parseFloat(const std::string &val, double &out)
    {
        if (val.empty())
            return false;
        try
        {
            size_t pos = 0;
            out = std::stod(val, &pos);
            if (pos != val.size())
                return false;
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    // Parse a double-quoted string. Returns true if parsed, false otherwise.
    bool parseString(const std::string &val, std::string &out)
    {
        if (val.size() < 2 || val.front() != '"' || val.back() != '"')
            return false;

        // Check for unescaped quotes inside
        for (size_t i = 1; i < val.size() - 1; ++i)
        {
            if (val[i] == '\\' && i + 1 < val.size() - 1)
            {
                // Escaped character, skip next
                ++i;
                continue;
            }
            if (val[i] == '"')
                return false; // Unescaped quote inside
        }

        out = val.substr(1, val.size() - 2);

        // Handle escape sequences
        std::string result;
        for (size_t i = 0; i < out.size(); ++i)
        {
            if (out[i] == '\\' && i + 1 < out.size())
            {
                char next = out[i+1];
                if (next == '"') result += '"';
                else if (next == '\\') result += '\\';
                else if (next == 'n') result += '\n';
                else if (next == 't') result += '\t';
                else if (next == 'r') result += '\r';
                else {
                    // Unknown escape, keep as is? TOML usually doesn't support arbitrary escapes.
                    // But for simplicity and robustness, let's just keep the backslash if unknown.
                    result += '\\';
                    result += next;
                }
                ++i;
            }
            else
            {
                result += out[i];
            }
        }
        out = result;
        return true;
    }

    // Extract the value part from a key = value line, handling comments.
    std::string extractValue(const std::string &line)
    {
        size_t eqPos = line.find('=');
        if (eqPos == std::string::npos)
            return "";

        std::string valPart = line.substr(eqPos + 1);

        // Check for comment
        // A # is a comment unless it's inside quotes.
        bool inQuotes = false;
        for (size_t i = 0; i < valPart.size(); ++i)
        {
            if (valPart[i] == '"')
                inQuotes = !inQuotes;
            else if (valPart[i] == '#' && !inQuotes)
            {
                valPart = valPart.substr(0, i);
                break;
            }
        }

        return trim(valPart);
    }

} // anonymous namespace

Settings parseSettings(const std::string &text, std::vector<std::string> *warnings)
{
    Settings s;
    int fileVersion = 0; // settings_version; files before 0.3 have none
    std::string currentSection = "";

    auto addWarning = [&](int lineNum, const std::string &msg) {
        if (warnings)
        {
            std::ostringstream oss;
            oss << "line " << lineNum << ": " << msg;
            warnings->push_back(oss.str());
        }
    };

    std::istringstream stream(text);
    std::string line;
    int lineNum = 0;

    while (std::getline(stream, line))
    {
        ++lineNum;

        // Remove CRLF or CR
        if (!line.empty() && line.back() == '\r')
            line.pop_back();

        std::string trimmedLine = trim(line);

        // Skip empty lines and comments
        if (trimmedLine.empty() || trimmedLine[0] == '#')
            continue;

        // Check for section header
        if (trimmedLine.front() == '[' && trimmedLine.back() == ']')
        {
            std::string sectionName = trimmedLine.substr(1, trimmedLine.size() - 2);
            // Validate section name (simple check: no spaces or invalid chars)
            bool validSection = true;
            for (char c : sectionName)
            {
                if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
                {
                    validSection = false;
                    break;
                }
            }

            if (!validSection || sectionName.empty())
            {
                addWarning(lineNum, "invalid section header");
                continue;
            }

            currentSection = sectionName;
            if (currentSection != "general" && currentSection != "input" && currentSection != "audio" && currentSection != "display")
                addWarning(lineNum, "unknown section");
            continue;
        }

        // One warning for an unknown section is enough: its keys are skipped quietly.
        if (!currentSection.empty() && currentSection != "general" && currentSection != "input" && currentSection != "audio" && currentSection != "display")
            continue;

        // Check for key = value pair
        size_t eqPos = trimmedLine.find('=');
        if (eqPos == std::string::npos)
        {
            addWarning(lineNum, "invalid line");
            continue;
        }

        std::string keyPart = trim(trimmedLine.substr(0, eqPos));
        std::string valPart = extractValue(trimmedLine);

        // Validate key (simple check: alphanumeric and underscores)
        bool validKey = true;
        for (char c : keyPart)
        {
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
            {
                validKey = false;
                break;
            }
        }

        if (!validKey || keyPart.empty())
        {
            addWarning(lineNum, "invalid key");
            continue;
        }

        // If no section is active, it's an error (unless it's a global setting, but our spec says sections are required)
        if (currentSection.empty())
        {
            addWarning(lineNum, "key outside of section");
            continue;
        }

        // Map key to snake_case for comparison
        std::string keySnake = "";
        for (char c : keyPart)
        {
            if (std::isupper(static_cast<unsigned char>(c)))
                keySnake += '_';
            keySnake += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }

        // Apply setting based on section and key
        bool applied = false;

        if (currentSection == "general")
        {
            if (keySnake == "skip_intros")
            {
                bool val;
                if (parseBool(valPart, val))
                {
                    s.skipIntros = val;
                    applied = true;
                }
                else
                {
                    addWarning(lineNum, "invalid boolean value");
                }
            }
            else if (keySnake == "pause_on_focus_loss")
            {
                bool val;
                if (parseBool(valPart, val))
                {
                    s.pauseOnFocusLoss = val;
                    applied = true;
                }
                else
                {
                    addWarning(lineNum, "invalid boolean value");
                }
            }
            else if (keySnake == "check_for_updates")
            {
                bool val;
                if (parseBool(valPart, val))
                {
                    s.checkForUpdates = val;
                    applied = true;
                }
                else
                {
                    addWarning(lineNum, "invalid boolean value");
                }
            }
            else if (keySnake == "settings_version")
            {
                int val;
                if (parseInt(valPart, val))
                {
                    fileVersion = val;
                    applied = true;
                }
                else
                {
                    addWarning(lineNum, "invalid integer value");
                }
            }
            else if (keySnake == "fast_loading")
            {
                bool val;
                if (parseBool(valPart, val))
                {
                    s.fastLoading = val;
                    applied = true;
                }
                else
                {
                    addWarning(lineNum, "invalid boolean value");
                }
            }
            else
            {
                addWarning(lineNum, "unknown key");
            }
        }
        else if (currentSection == "input")
        {
            if (keySnake == "stick_deadzone")
            {
                double val;
                if (parseFloat(valPart, val))
                {
                    if (val < 0.0 || val > 0.9)
                        addWarning(lineNum, "value out of range");
                    else
                    {
                        s.stickDeadzone = val;
                        applied = true;
                    }
                }
                else
                {
                    addWarning(lineNum, "invalid float value");
                }
            }
            else if (keySnake == "pad_device")
            {
                std::string val;
                if (parseString(valPart, val))
                {
                    s.padDevice = val;
                    applied = true;
                }
                else
                {
                    addWarning(lineNum, "invalid string value");
                }
            }
            else
            {
                addWarning(lineNum, "unknown key");
            }
        }
        else if (currentSection == "audio")
        {
            if (keySnake == "master_volume")
            {
                int val;
                if (parseInt(valPart, val))
                {
                    if (val < 0 || val > 100)
                        addWarning(lineNum, "value out of range");
                    else
                    {
                        s.masterVolume = val;
                        applied = true;
                    }
                }
                else
                {
                    addWarning(lineNum, "invalid integer value");
                }
            }
            else
            {
                addWarning(lineNum, "unknown key");
            }
        }
        else if (currentSection == "display")
        {
            if (keySnake == "aspect")
            {
                std::string val;
                if (!parseString(valPart, val))
                    addWarning(lineNum, "invalid string value");
                else if (val != "4:3" && val != "16:9")
                    addWarning(lineNum, "value out of range");
                else
                {
                    s.aspect = val;
                    applied = true;
                }
            }
            else if (keySnake == "renderer" || keySnake == "pcsx2_api")
            {
                std::string val;
                const bool renderer = keySnake == "renderer";
                if (!parseString(valPart, val))
                    addWarning(lineNum, "invalid string value");
                else if (renderer ? (val != "parallel" && val != "pcsx2")
                                  : (val != "dx11" && val != "dx12" && val != "vulkan"))
                    addWarning(lineNum, "value out of range");
                else
                {
                    (renderer ? s.renderer : s.pcsx2Api) = val;
                    applied = true;
                }
            }
            else if (keySnake == "native")
            {
                bool val;
                if (parseBool(valPart, val))
                {
                    s.native = val;
                    applied = true;
                }
                else
                    addWarning(lineNum, "invalid boolean value");
            }
            else if (keySnake == "frame_rate")
            {
                int val;
                if (!parseInt(valPart, val))
                    addWarning(lineNum, "invalid integer value");
                else if (val != 30 && val != 60)
                    addWarning(lineNum, "value out of range");
                else
                {
                    s.frameRate = val;
                    applied = true;
                }
            }
            else if (keySnake == "pcsx2_scale")
            {
                int val;
                if (!parseInt(valPart, val))
                    addWarning(lineNum, "invalid integer value");
                else if (val < 1 || val > 4)
                    addWarning(lineNum, "value out of range");
                else
                {
                    s.pcsx2Scale = val;
                    applied = true;
                }
            }
            else
            {
                addWarning(lineNum, "unknown key");
            }
        }
        else
        {
            // Unknown section
            addWarning(lineNum, "unknown section");
        }
    }

    // Files from before 0.3 saved fast_loading = false as their default, for the old fast-forward
    // of silent scenes (off since 0.1.1). 0.3's fast loading runs only while a level loads and is
    // on by default, so those files get the new default rather than a choice nobody made.
    if (fileVersion < 3)
        s.fastLoading = Settings{}.fastLoading;
    return s;
}

std::string formatSettings(const Settings &settings)
{
    std::ostringstream oss;

    // [general]
    oss << "[general]\n";
    oss << "settings_version = " << kSettingsVersion << "\n";
    oss << "skip_intros = " << (settings.skipIntros ? "true" : "false") << "\n";
    oss << "pause_on_focus_loss = " << (settings.pauseOnFocusLoss ? "true" : "false") << "\n";
    oss << "check_for_updates = " << (settings.checkForUpdates ? "true" : "false") << "\n";
    oss << "fast_loading = " << (settings.fastLoading ? "true" : "false") << "\n";

    // [input]
    oss << "[input]\n";
    oss << "stick_deadzone = " << settings.stickDeadzone << "\n";

    // Format padDevice with quotes, escaping internal quotes and backslashes
    std::string escapedPad;
    for (char c : settings.padDevice)
    {
        if (c == '"') escapedPad += "\\\"";
        else if (c == '\\') escapedPad += "\\\\";
        else escapedPad += c;
    }
    oss << "pad_device = \"" << escapedPad << "\"\n";

    // [audio]
    oss << "[audio]\n";
    oss << "master_volume = " << settings.masterVolume << "\n";

    // [display]
    oss << "[display]\n";
    oss << "aspect = \"" << settings.aspect << "\"\n";
    oss << "renderer = \"" << settings.renderer << "\"\n";
    oss << "pcsx2_api = \"" << settings.pcsx2Api << "\"\n";
    oss << "pcsx2_scale = " << settings.pcsx2Scale << "\n";
    oss << "native = " << (settings.native ? "true" : "false") << "\n";
    oss << "frame_rate = " << settings.frameRate << "\n";

    return oss.str();
}

Settings loadSettings(const std::string &path, std::vector<std::string> *warnings)
{
    std::ifstream file(path);
    if (!file.is_open())
    {
        // Missing file gives defaults with no warning
        return Settings();
    }

    std::ostringstream ss;
    ss << file.rdbuf();
    std::string content = ss.str();

    return parseSettings(content, warnings);
}

bool saveSettings(const std::string &path, const Settings &settings)
{
    std::string tmpPath = path + ".tmp";
    std::ofstream file(tmpPath);
    if (!file.is_open())
        return false;

    std::string content = formatSettings(settings);
    file << content;

    if (file.fail() || file.bad())
        return false;

    file.close();

    // Not std::rename: on Windows it fails when the target exists. This one replaces it.
    std::error_code error;
    std::filesystem::rename(tmpPath, path, error);
    return !error;
}

} // namespace cw::host
