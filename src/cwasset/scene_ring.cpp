// See scene_ring.h. Windows file mappings in the page file; Linux (shm_open) is still to do.

#include "scene_ring.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace cw::ring
{
    bool Mapping::create(const std::string &name)
    {
#ifdef _WIN32
        const uint64_t size = totalBytes();
        handle_ = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, static_cast<DWORD>(size >> 32),
                                     static_cast<DWORD>(size), name.c_str());
        if (!handle_)
            return false;
        view_ = MapViewOfFile(handle_, FILE_MAP_ALL_ACCESS, 0, 0, 0);
        if (!view_)
        {
            close();
            return false;
        }
        // A viewer may hold the mapping from an earlier run: start it over, magic last.
        Header *h = header();
        h->magic = 0;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        h->version = kVersion;
        h->slots = kSlots;
        h->captureVersion = 0;
        h->slotBytes = kSlotBytes;
        h->assetBytes = kAssetBytes;
        h->assetsUsed.store(0);
        h->assetsDropped.store(0);
        h->latest.store(0);
        for (Slot &s : h->slot)
        {
            s.seq.store(0);
            s.frame = s.bytes = s.publishedMicros = 0;
        }
        h->session.store(GetTickCount64());
        std::atomic_thread_fence(std::memory_order_seq_cst);
        h->magic = kMagic;
        return true;
#else
        (void)name;
        return false;
#endif
    }

    bool Mapping::open(const std::string &name)
    {
#ifdef _WIN32
        handle_ = OpenFileMappingA(FILE_MAP_READ, FALSE, name.c_str());
        if (!handle_)
            return false;
        view_ = MapViewOfFile(handle_, FILE_MAP_READ, 0, 0, 0);
        if (!view_ || header()->magic != kMagic || header()->version != kVersion)
        {
            close();
            return false;
        }
        return true;
#else
        (void)name;
        return false;
#endif
    }

    void Mapping::close()
    {
#ifdef _WIN32
        if (view_)
            UnmapViewOfFile(view_);
        if (handle_)
            CloseHandle(handle_);
#endif
        view_ = nullptr;
        handle_ = nullptr;
    }
}
