#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace bedrocktools::core::rtti {

void** vtable(std::string_view typeName);
void** binaryStreamVtable();
void** readOnlyBinaryStreamVtable();
void** actorManagerVtable();
void** loopbackPacketSenderVtable();
void* virtualFunction(std::string_view typeName, std::size_t slot);
void** vtableFromEntry(const void* slot0Address);
void* vtableSlotFromEntry(const void* slot0Address, std::size_t targetSlot);
bool isInstance(const void* object, std::string_view typeName);
bool isExecutableAddress(const void* address);
std::uintptr_t libraryBase();
std::string detectMinecraftVersion();

}
