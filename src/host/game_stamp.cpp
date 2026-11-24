// Implements SHA-256 and game stamp helpers declared in game_stamp.h.

#include "game_stamp.h"

#include <vector>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>

namespace cw::host
{
    namespace
    {
        // SHA-256 constants (first 32 bits of the fractional parts of the cube roots of the first 64 primes)
        inline constexpr std::array<uint32_t, 64> kSha256K = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
        };

        // Right rotate for uint32_t
        inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

        // SHA-256 compression function state update
        void sha256_compress(uint32_t h[8], const uint8_t block[64])
        {
            uint32_t w[64];
            for (int i = 0; i < 16; ++i) {
                w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
                       (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                       (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
                       static_cast<uint32_t>(block[i * 4 + 3]);
            }
            for (int i = 16; i < 64; ++i) {
                uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
                uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
                w[i] = w[i - 16] + s0 + w[i - 7] + s1;
            }

            uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
            uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];

            for (int i = 0; i < 64; ++i) {
                uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
                uint32_t ch = (e & f) ^ (~e & g);
                uint32_t temp1 = hh + S1 + ch + kSha256K[i] + w[i];
                uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
                uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
                uint32_t temp2 = S0 + maj;

                hh = g; g = f; f = e;
                e = d + temp1;
                d = c; c = b; b = a;
                a = temp1 + temp2;
            }

            h[0] += a; h[1] += b; h[2] += c; h[3] += d;
            h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
        }

        // Convert SHA-256 state to lowercase hex string
        std::string stateToHex(const uint32_t h[8])
        {
            std::ostringstream oss;
            for (int i = 0; i < 8; ++i) {
                oss << std::hex << std::setfill('0') << std::setw(8) << h[i];
            }
            return oss.str();
        }

        // Case-insensitive comparison of two SHA-256 hex strings
        bool sha256Equal(const std::string &a, const std::string &b)
        {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i) {
                char ca = a[i], cb = b[i];
                if (ca >= 'A' && ca <= 'Z') ca += 32;
                if (cb >= 'A' && cb <= 'Z') cb += 32;
                if (ca != cb) return false;
            }
            return true;
        }
    }

    std::string sha256Hex(const void *data, size_t size)
    {
        uint32_t h[8] = {
            0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
            0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
        };

        const uint8_t *bytes = static_cast<const uint8_t *>(data);
        size_t remaining = size;

        // Process full 64-byte blocks
        while (remaining >= 64) {
            sha256_compress(h, bytes);
            bytes += 64;
            remaining -= 64;
        }

        // Build padding block
        std::array<uint8_t, 64> block = {};
        size_t copyLen = std::min(remaining, sizeof(block));
        if (copyLen > 0) {
            std::memcpy(block.data(), bytes, copyLen);
        }

        // Add padding: bit 1 followed by zeros, then length in bits as 64-bit big-endian
        block[copyLen] = 0x80;
        uint64_t bitLength = size * 8;

        // If the length doesn't fit after the padding bit, it goes in a second block
        if (copyLen > 55) {
            sha256_compress(h, block.data());
            std::fill(block.begin(), block.end(), 0);
        }
        for (int i = 0; i < 8; ++i) {
            block[sizeof(block) - 1 - i] = static_cast<uint8_t>(bitLength >> (i * 8));
        }

        sha256_compress(h, block.data());

        return stateToHex(h);
    }

    std::optional<std::string> sha256File(const std::string &path)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open()) {
            return std::nullopt;
        }

        uint32_t h[8] = {
            0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
            0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
        };

        std::vector<uint8_t> buffer(1024 * 1024); // on the heap: 1 MB overflows a thread's default stack
        uint64_t totalBytes = 0;
        
        // Buffer for incomplete block
        std::array<uint8_t, 64> partialBlock = {};
        size_t partialLen = 0;

        auto processPartialBlock = [&]() {
            // Runs even with nothing left over: a file of whole blocks still needs its padding block.
            uint64_t bitLength = totalBytes * 8;
            std::array<uint8_t, 64> block = {};
            
            size_t copyLen = std::min(partialLen, sizeof(block));
            if (copyLen > 0) {
                std::memcpy(block.data(), partialBlock.data(), copyLen);
            }
            
            block[partialLen] = 0x80;
            
            if (partialLen > 55) {
                sha256_compress(h, block.data());
                std::fill(block.begin(), block.end(), 0);
                for (int i = 0; i < 8; ++i) {
                    block[sizeof(block) - 1 - i] = static_cast<uint8_t>(bitLength >> (i * 8));
                }
            } else {
                for (int i = 0; i < 8; ++i) {
                    block[sizeof(block) - 1 - i] = static_cast<uint8_t>(bitLength >> (i * 8));
                }
            }
            
            sha256_compress(h, block.data());
            partialLen = 0;
        };

        while (file.good()) {
            file.read(reinterpret_cast<char *>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
            std::streamsize bytesRead = file.gcount();
            if (bytesRead == 0) break;

            const uint8_t *data = buffer.data();
            size_t remaining = static_cast<size_t>(bytesRead);

            // First, fill any partial block from previous iteration
            if (partialLen > 0) {
                size_t need = 64 - partialLen;
                size_t copyAmt = std::min(remaining, need);
                
                // Copy new data into partial block
                for (size_t i = 0; i < copyAmt; ++i) {
                    partialBlock[partialLen + i] = data[i];
                }
                
                remaining -= copyAmt;
                data += copyAmt;
                partialLen += copyAmt;
                
                if (partialLen == 64) {
                    sha256_compress(h, partialBlock.data());
                    partialLen = 0;
                }
            }

            // Process full blocks from remaining data
            while (remaining >= 64) {
                sha256_compress(h, data);
                data += 64;
                remaining -= 64;
            }

            // Store any remaining bytes in partial block
            if (remaining > 0) {
                for (size_t i = 0; i < remaining; ++i) {
                    partialBlock[i] = data[i];
                }
                partialLen = remaining;
            }

            totalBytes += static_cast<uint64_t>(bytesRead);
        }

        // Process any remaining partial block
        processPartialBlock();

        return stateToHex(h);
    }

    bool isKnownRetailElf(const std::string &sha256)
    {
        return sha256Equal(sha256, kRetailElfSha256);
    }

    std::string formatStamp(const GameStamp &stamp)
    {
        std::ostringstream oss;
        oss << "elf_sha256=" << stamp.elfSha256 << "\n"
            << "recompiler_version=" << stamp.recompilerVersion << "\n"
            << "config_version=" << stamp.configVersion << "\n";
        return oss.str();
    }

    std::optional<GameStamp> parseStamp(const std::string &text)
    {
        GameStamp stamp;
        bool hasElf = false, hasRecompiler = false, hasConfig = false;

        std::istringstream stream(text);
        std::string line;

        while (std::getline(stream, line)) {
            // Remove trailing CR if present
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }

            // Skip blank lines
            if (line.empty()) continue;

            // Find key=value separator
            auto eqPos = line.find('=');
            if (eqPos == std::string::npos) continue;

            std::string key = line.substr(0, eqPos);
            std::string value = line.substr(eqPos + 1);

            if (key == "elf_sha256") {
                stamp.elfSha256 = value;
                hasElf = true;
            } else if (key == "recompiler_version") {
                stamp.recompilerVersion = value;
                hasRecompiler = true;
            } else if (key == "config_version") {
                stamp.configVersion = value;
                hasConfig = true;
            }
            // Ignore unknown keys
        }

        if (!hasElf || !hasRecompiler || !hasConfig) {
            return std::nullopt;
        }

        if (stamp.elfSha256.empty() || stamp.recompilerVersion.empty() || stamp.configVersion.empty()) {
            return std::nullopt;
        }

        return stamp;
    }

    bool needsRebuild(const std::optional<GameStamp> &have, const GameStamp &want)
    {
        if (!have.has_value()) {
            return true;
        }

        // Compare each field case-insensitively for SHA-256, exactly for others
        if (!sha256Equal(have->elfSha256, want.elfSha256)) {
            return true;
        }

        if (have->recompilerVersion != want.recompilerVersion) {
            return true;
        }

        if (have->configVersion != want.configVersion) {
            return true;
        }

        return false;
    }
}
