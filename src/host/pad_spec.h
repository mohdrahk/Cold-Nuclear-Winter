// Pure parsing for scripted pad input. No runtime includes: these functions
// turn a --pad spec or the contents of a --pad-file into PadItems and nothing
// else. pad_script.cpp applies the items as the game reads the pad.
//
// Items, one per line in a --pad-file or separated by commas in --pad:
//   SECONDS:BUTTON[+BUTTON]                    a press, held for a few reads
//   SECONDS:BUTTON[+BUTTON]:hold=S             held for S seconds of wall clock
//   SECONDS:stick:lx=V[:ly=V][:rx=V][:ry=V][:hold=S]
// SECONDS is seconds since the host started. V is a stick byte, 0 to 255.
#pragma once

#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace cw::host
{
    enum class PadItemKind
    {
        Press, // SECONDS:BUTTON[+BUTTON]: held a few reads, then released
        Hold,  // SECONDS:BUTTON[+BUTTON]:hold=S: held S seconds of wall clock
        Stick, // SECONDS:stick:lx=V[:ly=V][:rx=V][:ry=V][:hold=S]
    };

    struct PadItem
    {
        PadItemKind kind = PadItemKind::Press;
        double at = 0;      // seconds since the host started
        uint16_t mask = 0;  // button bits (libpad bytes 2 and 3, active low)
        std::string text;   // the item after "SECONDS:", for logging
        bool hasHold = false;
        double hold = 0;    // Hold/Stick: how long, seconds of wall clock
        int lx = -1, ly = -1, rx = -1, ry = -1; // Stick axes, -1 = unset
    };

    namespace pad_detail
    {
        struct Button
        {
            const char *name;
            uint16_t mask;
        };
        constexpr Button kButtons[] = {
            {"select", 0x0100}, {"l3", 0x0200},     {"r3", 0x0400},    {"start", 0x0800},
            {"up", 0x1000},     {"right", 0x2000},  {"down", 0x4000},  {"left", 0x8000},
            {"l2", 0x0001},     {"r2", 0x0002},     {"l1", 0x0004},    {"r1", 0x0008},
            {"triangle", 0x0010}, {"circle", 0x0020}, {"cross", 0x0040}, {"square", 0x0080},
        };

        inline bool parseButtons(const std::string &text, uint16_t &mask)
        {
            mask = 0;
            std::stringstream names(text);
            std::string name;
            while (std::getline(names, name, '+'))
            {
                bool found = false;
                for (const Button &b : kButtons)
                    if (name == b.name)
                    {
                        mask |= b.mask;
                        found = true;
                    }
                if (!found)
                    return false;
            }
            return mask != 0;
        }

        inline bool parseNonNegativeDouble(const std::string &s, double &out)
        {
            if (s.empty())
                return false;
            errno = 0;
            char *end = nullptr;
            const double v = std::strtod(s.c_str(), &end);
            if (end != s.c_str() + s.size() || errno == ERANGE || !std::isfinite(v) || v < 0.0)
                return false;
            out = v;
            return true;
        }

        inline bool parseByte(const std::string &s, int &out)
        {
            if (s.empty() || s.size() > 3)
                return false;
            for (const char c : s)
                if (c < '0' || c > '9')
                    return false;
            const int v = std::atoi(s.c_str());
            if (v > 255)
                return false;
            out = v;
            return true;
        }

        inline std::string trim(const std::string &s)
        {
            size_t a = 0, b = s.size();
            while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r'))
                ++a;
            while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r'))
                --b;
            return s.substr(a, b - a);
        }
    }

    // Parse one item (no commas, no newline). On failure returns false and
    // sets error to a one-line reason.
    inline bool parsePadItem(const std::string &item, PadItem &out, std::string &error)
    {
        out = PadItem{};
        std::vector<std::string> tokens;
        {
            std::stringstream ss(item);
            std::string tok;
            while (std::getline(ss, tok, ':'))
                tokens.push_back(tok);
        }
        if (tokens.size() < 2)
        {
            error = "expected SECONDS:BUTTON or SECONDS:stick:...";
            return false;
        }
        if (!pad_detail::parseNonNegativeDouble(tokens[0], out.at))
        {
            error = "bad seconds '" + tokens[0] + "'";
            return false;
        }
        out.text = item.substr(item.find(':') + 1);

        if (tokens[1] == "stick")
        {
            out.kind = PadItemKind::Stick;
            for (size_t i = 2; i < tokens.size(); ++i)
            {
                const std::string &t = tokens[i];
                if (t.rfind("hold=", 0) == 0)
                {
                    if (out.hasHold)
                    {
                        error = "duplicate hold";
                        return false;
                    }
                    if (!pad_detail::parseNonNegativeDouble(t.substr(5), out.hold))
                    {
                        error = "bad hold '" + t.substr(5) + "'";
                        return false;
                    }
                    out.hasHold = true;
                    continue;
                }
                const size_t eq = t.find('=');
                if (eq == std::string::npos)
                {
                    error = "bad stick axis '" + t + "'";
                    return false;
                }
                int value = -1;
                if (!pad_detail::parseByte(t.substr(eq + 1), value))
                {
                    error = "bad stick value '" + t + "'";
                    return false;
                }
                int *dest = nullptr;
                if (t.substr(0, eq) == "lx")
                    dest = &out.lx;
                else if (t.substr(0, eq) == "ly")
                    dest = &out.ly;
                else if (t.substr(0, eq) == "rx")
                    dest = &out.rx;
                else if (t.substr(0, eq) == "ry")
                    dest = &out.ry;
                else
                {
                    error = "unknown stick axis '" + t.substr(0, eq) + "'";
                    return false;
                }
                if (*dest != -1)
                {
                    error = "duplicate stick axis '" + t.substr(0, eq) + "'";
                    return false;
                }
                *dest = value;
            }
            if (out.lx < 0 && out.ly < 0 && out.rx < 0 && out.ry < 0)
            {
                error = "stick item sets no axes";
                return false;
            }
            return true;
        }

        out.kind = PadItemKind::Press;
        if (!pad_detail::parseButtons(tokens[1], out.mask))
        {
            error = "unknown button in '" + tokens[1] + "'";
            return false;
        }
        if (tokens.size() >= 3)
        {
            if (tokens.size() > 3 || tokens[2].rfind("hold=", 0) != 0)
            {
                error = "expected :hold=S after the buttons";
                return false;
            }
            if (!pad_detail::parseNonNegativeDouble(tokens[2].substr(5), out.hold))
            {
                error = "bad hold '" + tokens[2].substr(5) + "'";
                return false;
            }
            out.kind = PadItemKind::Hold;
            out.hasHold = true;
        }
        return true;
    }

    // Parse a --pad spec: items separated by commas.
    inline bool parsePadSpec(const std::string &spec, std::vector<PadItem> &items, std::string &error)
    {
        items.clear();
        std::stringstream ss(spec);
        std::string item;
        while (std::getline(ss, item, ','))
        {
            PadItem p;
            if (!parsePadItem(item, p, error))
            {
                error = "item '" + item + "': " + error;
                return false;
            }
            items.push_back(std::move(p));
        }
        return true;
    }

    // Parse --pad-file contents: one item per line, '#' starts a comment,
    // blank lines are ignored. A bad line fails with its line number.
    inline bool parsePadFile(const std::string &text, std::vector<PadItem> &items, std::string &error)
    {
        items.clear();
        std::stringstream ss(text);
        std::string line;
        int lineNo = 0;
        while (std::getline(ss, line))
        {
            ++lineNo;
            const size_t hash = line.find('#');
            if (hash != std::string::npos)
                line.erase(hash);
            line = pad_detail::trim(line);
            if (line.empty())
                continue;
            PadItem p;
            if (!parsePadItem(line, p, error))
            {
                error = "line " + std::to_string(lineNo) + ": " + error;
                return false;
            }
            items.push_back(std::move(p));
        }
        return true;
    }
}
