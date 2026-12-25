#pragma once
// The one game build this client knows: Minecraft Bedrock 1.26.71.1 (GDK, x64). Offsets differ between
// builds, so everything else is refused. The exe's CodeView record ("RSDS" + GUID of its PDB) identifies the
// build exactly.
#include <cstdint>
#include <cstring>
#include <windows.h>

namespace Build
{
    constexpr uintptr_t kDebugId = 0x10BE7E44; // RVA of the record
    constexpr uint8_t kDebugGuid[16] = {0x3F, 0x86, 0xA5, 0x4E, 0x05, 0x5B, 0xC4, 0xB2, 0x4C, 0x4C, 0x44, 0x20, 0x50, 0x44, 0x42, 0x2E};

    inline bool Supported()
    {
        __try
        {
            const auto* record = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr)) + kDebugId;
            return !memcmp(record, "RSDS", 4) && !memcmp(record + 4, kDebugGuid, 16);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false; // a smaller exe: that address isn't there
        }
    }
}
