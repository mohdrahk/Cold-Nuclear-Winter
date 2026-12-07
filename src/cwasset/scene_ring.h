// The live link between the game and the native renderer (docs/NATIVE_PORT.md, R5): a shared
// memory ring, as Burnout 3 Native feeds its renderer. The game never waits for the renderer.
//
// Both sides use the scene capture's record format ([u32 type, u32 size, payload], see
// src/host/scene_capture.cpp). Records go to one of two places:
//
//  * Assets (types 5 geometry, 6 caller, 9 raster, 10 texture, 13 file) are written once and must not be
//    lost, so they go to an append-only region: the reader keeps its own offset into it. If it
//    fills up, later assets are dropped and `assetsDropped` counts them.
//  * Everything else belongs to one game frame. The game collects a frame's records and, when
//    the next frame starts, copies them into slot (sequence % slots) under a sequence lock: the
//    slot's `seq` is odd while it is written and 2 * sequence + 2 once it is complete; then
//    `latest` becomes the sequence. A reader copies the latest slot and keeps the copy only if
//    `seq` is the same before and after. Frames the reader does not get to are skipped.
//
// Free of the game's headers and of windows.h (whose macros clash with the runtime's), so the
// game (MinGW clang) and cwreplay (MSVC) share it; the mapping itself is in scene_ring.cpp.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>


namespace cw::ring
{
    constexpr uint32_t kMagic = 0x52535743u; // "CWSR"
    constexpr uint32_t kVersion = 1u;
    constexpr uint32_t kSlots = 4u;
    constexpr uint64_t kSlotBytes = 8ull << 20;    // 8 MB per frame
    constexpr uint64_t kAssetBytes = 96ull << 20;  // 96 MB of assets per session
    constexpr const char *kDefaultName = "ColdWinterSceneRing";

    struct Slot
    {
        std::atomic<uint64_t> seq;
        uint64_t frame; // the game frame (RwCameraShowRaster count) the records belong to
        uint64_t bytes;
        uint64_t publishedMicros; // the game's clock when the slot was published
    };

    struct Header
    {
        uint32_t magic, version, slots, captureVersion;
        uint64_t slotBytes, assetBytes;
        std::atomic<uint64_t> assetsUsed;    // bytes of asset records written
        std::atomic<uint64_t> assetsDropped; // asset records that did not fit
        std::atomic<uint64_t> latest;        // sequence of the newest complete frame, 0 for none
        std::atomic<uint64_t> session;       // changes when the game starts again
        Slot slot[kSlots];
    };

    inline uint64_t totalBytes()
    {
        return sizeof(Header) + kAssetBytes + kSlots * kSlotBytes;
    }

    inline uint8_t *assets(Header *h)
    {
        return reinterpret_cast<uint8_t *>(h) + sizeof(Header);
    }

    inline uint8_t *slotData(Header *h, uint32_t index)
    {
        return assets(h) + h->assetBytes + static_cast<uint64_t>(index) * h->slotBytes;
    }

    inline bool isAsset(uint32_t type)
    {
        return type == 5 || type == 6 || type == 9 || type == 10 || type == 13 || type == 17 || type == 22;
    }

    // A mapping of the ring; create on the game's side, open on the renderer's (scene_ring.cpp).
    class Mapping
    {
    public:
        ~Mapping() { close(); }
        bool create(const std::string &name);
        bool open(const std::string &name);
        void close();
        Header *header() const { return static_cast<Header *>(view_); }
        bool isOpen() const { return view_ != nullptr; }

    private:
        void *handle_ = nullptr;
        void *view_ = nullptr;
    };

    // The renderer's side: new asset bytes since the last call, and the newest complete frame.
    class Reader
    {
    public:
        explicit Reader(Header *h) : h_(h), session_(h ? h->session.load() : 0) {}

        // Asset records written since the last call (whole records only).
        std::vector<uint8_t> newAssets()
        {
            std::vector<uint8_t> out;
            const uint64_t used = h_->assetsUsed.load(std::memory_order_acquire);
            if (used > assetOffset_)
            {
                out.assign(assets(h_) + assetOffset_, assets(h_) + used);
                assetOffset_ = used;
            }
            return out;
        }

        // The newest complete frame's records if it is newer than the last one returned.
        bool newestFrame(std::vector<uint8_t> &out, uint64_t &frame, uint64_t &sequence, uint64_t &micros)
        {
            for (int attempt = 0; attempt < 4; ++attempt)
            {
                const uint64_t latest = h_->latest.load(std::memory_order_acquire);
                if (latest == 0 || latest == lastSequence_)
                    return false;
                Slot &s = h_->slot[latest % h_->slots];
                const uint64_t before = s.seq.load(std::memory_order_acquire);
                if (before != 2 * latest + 2)
                    continue; // already being overwritten: take the next one
                const uint64_t bytes = s.bytes;
                frame = s.frame;
                micros = s.publishedMicros;
                if (bytes > h_->slotBytes)
                    continue;
                out.assign(slotData(h_, static_cast<uint32_t>(latest % h_->slots)),
                           slotData(h_, static_cast<uint32_t>(latest % h_->slots)) + bytes);
                std::atomic_thread_fence(std::memory_order_acquire);
                if (s.seq.load(std::memory_order_relaxed) != before)
                    continue;
                skipped_ += lastSequence_ && latest > lastSequence_ + 1 ? latest - lastSequence_ - 1 : 0;
                lastSequence_ = latest;
                sequence = latest;
                return true;
            }
            return false;
        }

        bool restarted() const { return h_->session.load() != session_; }
        uint64_t skipped() const { return skipped_; }

    private:
        Header *h_;
        uint64_t session_;
        uint64_t assetOffset_ = 0, lastSequence_ = 0, skipped_ = 0;
    };
}
