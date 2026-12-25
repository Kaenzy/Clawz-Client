#pragma once
// The one game build this client knows: Minecraft Bedrock 1.26.51.1 (GDK, x64). Offsets differ between
// builds, so everything else is refused. The exe's CodeView record ("RSDS" + GUID of its PDB) identifies the
// build exactly; Windows_Client_26.51.pdb, which the offsets were checked against, has the same GUID.
#include <cstdint>
#include <cstring>
#include <windows.h>

namespace Build
{
    constexpr uintptr_t kDebugId = 0xF0010F4; // RVA of the record
    constexpr uint8_t kDebugGuid[16] = {0xA9, 0xB4, 0x53, 0x03, 0xAA, 0x3E, 0xE2, 0xE2, 0x4C, 0x4C, 0x44, 0x20, 0x50, 0x44, 0x42, 0x2E};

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
