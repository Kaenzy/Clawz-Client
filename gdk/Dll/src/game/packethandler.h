#pragma once
#include <cstdint>

// The client's packet handler (LegacyClientNetworkHandler), 0 outside a world. `handle` = one of its virtual functions, which it is known by.
uintptr_t PacketHandler(void* handle);
