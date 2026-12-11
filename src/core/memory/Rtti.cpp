#include "Rtti.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <limits>
#include <link.h>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace bedrocktools::core::rtti {
namespace {

struct Segment {
    std::uintptr_t begin{};
    std::uintptr_t end{};
    std::uint32_t flags{};
};

struct Image {
    std::uintptr_t base{};
    std::vector<Segment> segments;
};

Image loadImage() {
    Image image;
    dl_iterate_phdr([](dl_phdr_info* info, std::size_t, void* opaque) {
        if (!info || !opaque) return 0;
        const char* name = info->dlpi_name;
        if (!name) return 0;
        std::string_view path(name);
        const auto position = path.find_last_of('/');
        const auto base = position == std::string_view::npos ? path : path.substr(position + 1U);
        if (base != "libminecraftpe.so") return 0;
        auto* image = static_cast<Image*>(opaque);
        image->base = static_cast<std::uintptr_t>(info->dlpi_addr);
        for (std::size_t i = 0; i < info->dlpi_phnum; ++i) {
            const auto& phdr = info->dlpi_phdr[i];
            if (phdr.p_type != PT_LOAD || (phdr.p_flags & PF_R) == 0 || phdr.p_memsz == 0) continue;
            const auto begin = static_cast<std::uintptr_t>(info->dlpi_addr + phdr.p_vaddr);
            image->segments.push_back({begin, begin + phdr.p_memsz, static_cast<std::uint32_t>(phdr.p_flags)});
        }
        return 1;
    }, &image);
    return image;
}

const Image& image() {
    static const Image instance = loadImage();
    return instance;
}

bool inExecutable(std::uintptr_t address) {
    for (const auto& segment : image().segments) {
        if ((segment.flags & PF_X) != 0 && address >= segment.begin && address < segment.end) return true;
    }
    return false;
}

std::vector<std::uintptr_t> findNames(std::string_view name) {
    std::vector<std::uintptr_t> results;
    std::string needle;
    needle.reserve(name.size() + 2);
    needle.push_back('\0');
    needle.append(name);
    needle.push_back('\0');
    const auto* first = reinterpret_cast<const unsigned char*>(needle.data());
    const auto* last = first + needle.size();
    // Search non-executable read-only segments first, then executable segments (some Android builds merge .rodata into PF_R|PF_X)
    for (int pass = 0; pass < 2; ++pass) {
        for (const auto& segment : image().segments) {
            const bool isExec = (segment.flags & PF_X) != 0;
            if ((pass == 0 && isExec) || (pass == 1 && !isExec)) continue;
            if ((segment.flags & PF_W) != 0) continue;
            const auto* begin = reinterpret_cast<const unsigned char*>(segment.begin);
            const auto* end = reinterpret_cast<const unsigned char*>(segment.end);
            const auto* cur = begin;
            while (cur < end) {
                const auto* found = std::search(cur, end, first, last);
                if (found == end) break;
                results.push_back(reinterpret_cast<std::uintptr_t>(found + 1));
                cur = found + 1;
            }
        }
        if (!results.empty()) break;
    }
    return results;
}

std::vector<std::uintptr_t> findPointers(std::uintptr_t value) {
    std::vector<std::uintptr_t> result;
    for (const auto& segment : image().segments) {
        if ((segment.flags & PF_X) != 0) continue;
        auto begin = (segment.begin + alignof(std::uintptr_t) - 1) & ~(alignof(std::uintptr_t) - 1);
        for (auto address = begin; address + sizeof(std::uintptr_t) <= segment.end; address += sizeof(std::uintptr_t)) {
            std::uintptr_t candidate{};
            std::memcpy(&candidate, reinterpret_cast<const void*>(address), sizeof(candidate));
            if (candidate == value) result.push_back(address);
        }
    }
    return result;
}

bool inReadableRange(std::uintptr_t address, std::size_t bytes) {
    if (address == 0 || bytes == 0 || address > std::numeric_limits<std::uintptr_t>::max() - bytes) return false;
    for (const auto& segment : image().segments) {
        if ((segment.flags & PF_R) != 0 && address >= segment.begin && address + bytes <= segment.end) return true;
    }
    return false;
}

void** resolve(std::string_view typeName) {
    // Fast path: check exported Itanium vtable symbol (_ZTV<typeName>)
    if (!typeName.empty() && typeName.size() < 120) {
        std::string ztv = "_ZTV";
        ztv.append(typeName);
        if (void* sym = dlsym(RTLD_DEFAULT, ztv.c_str())) {
            auto** addressPoint = reinterpret_cast<void**>(sym) + 2;
            const auto first = reinterpret_cast<std::uintptr_t>(addressPoint[0]);
            if (inExecutable(first)) return addressPoint;
        }
    }
    for (const auto name : findNames(typeName)) {
        for (const auto nameRef : findPointers(name)) {
            if (nameRef < sizeof(std::uintptr_t)) continue;
            const auto typeInfo = nameRef - sizeof(std::uintptr_t);
            for (const auto typeInfoRef : findPointers(typeInfo)) {
                if (typeInfoRef < sizeof(std::intptr_t)) continue;
                if (!inReadableRange(typeInfoRef - sizeof(std::intptr_t), sizeof(std::intptr_t) + 3 * sizeof(std::uintptr_t))) {
                    continue;
                }
                std::intptr_t offsetToTop{};
                std::memcpy(&offsetToTop, reinterpret_cast<const void*>(typeInfoRef - sizeof(std::intptr_t)), sizeof(offsetToTop));
                if (offsetToTop != 0) continue;
                auto** addressPoint = reinterpret_cast<void**>(typeInfoRef + sizeof(std::uintptr_t));
                const auto first = reinterpret_cast<std::uintptr_t>(addressPoint[0]);
                const auto second = reinterpret_cast<std::uintptr_t>(addressPoint[1]);
                if (inExecutable(first) && (inExecutable(second) || second == 0)) return addressPoint;
            }
        }
    }
    return nullptr;
}

std::mutex cacheMutex;
std::unordered_map<std::string, void**> cache;

}

void** vtable(std::string_view typeName) {
    std::lock_guard lock(cacheMutex);
    const std::string key(typeName);
    const auto found = cache.find(key);
    if (found != cache.end()) return found->second;
    auto** result = resolve(typeName);
    cache.emplace(key, result);
    return result;
}

void* virtualFunction(std::string_view typeName, std::size_t slot) {
    auto** table = vtable(typeName);
    return table ? table[slot] : nullptr;
}

void** vtableFromEntry(const void* slot0Address) {
    if (!slot0Address) return nullptr;
    const auto target = reinterpret_cast<std::uintptr_t>(slot0Address);
    constexpr std::size_t neededBytes = 6 * sizeof(std::uintptr_t);
    for (const auto ref : findPointers(target)) {
        if (ref < 2 * sizeof(std::uintptr_t)) continue;
        if (!inReadableRange(ref - 2 * sizeof(std::uintptr_t), neededBytes)) continue;
        std::intptr_t offsetToTop{};
        std::memcpy(&offsetToTop, reinterpret_cast<const void*>(ref - 2 * sizeof(std::uintptr_t)), sizeof(offsetToTop));
        if (offsetToTop != 0) continue;
        auto** vt = reinterpret_cast<void**>(ref);
        const auto s1 = reinterpret_cast<std::uintptr_t>(vt[1]);
        const auto s2 = reinterpret_cast<std::uintptr_t>(vt[2]);
        if (inExecutable(s1) && inExecutable(s2)) return vt;
    }
    return nullptr;
}

void* vtableSlotFromEntry(const void* slot0Address, std::size_t targetSlot) {
    auto** vt = vtableFromEntry(slot0Address);
    if (!vt) return nullptr;
    const auto ref = reinterpret_cast<std::uintptr_t>(vt);
    if (!inReadableRange(ref, (targetSlot + 1) * sizeof(std::uintptr_t))) return nullptr;
    const auto st = reinterpret_cast<std::uintptr_t>(vt[targetSlot]);
    return inExecutable(st) ? vt[targetSlot] : nullptr;
}

bool isInstance(const void* object, std::string_view typeName) {
    if (!object) return false;
    auto** expected = vtable(typeName);
    if (!expected) return false;
    return *reinterpret_cast<void***>(const_cast<void*>(object)) == expected;
}

bool isExecutableAddress(const void* address) {
    if (!address) return false;
    return inExecutable(reinterpret_cast<std::uintptr_t>(address));
}

std::uintptr_t libraryBase() {
    return image().base;
}

std::string detectMinecraftVersion() {
    // Scan read-only data segments of libminecraftpe.so for common version tag patterns
    // such as "1.21.100", "1.26.62", etc. preceded by "v" or NUL and followed by NUL/space.
    const auto isDigit = [](unsigned char c) { return c >= '0' && c <= '9'; };
    for (const auto& segment : image().segments) {
        if ((segment.flags & PF_W) != 0) continue;
        const auto* begin = reinterpret_cast<const unsigned char*>(segment.begin);
        const auto* end = reinterpret_cast<const unsigned char*>(segment.end);
        const std::size_t size = static_cast<std::size_t>(end - begin);
        if (size < 8) continue;
        // Look for "v1.2" or "\01.2" markers commonly emitted in Bedrock build strings
        static constexpr std::string_view markers[] = {
            "MinecraftVersion=",
            "\"minecraft_version\":\"",
            "BedrockDedicatedServer/",
        };
        for (const auto marker : markers) {
            const auto* first = reinterpret_cast<const unsigned char*>(marker.data());
            const auto* found = std::search(begin, end, first, first + marker.size());
            if (found != end) {
                const auto* cur = found + marker.size();
                std::string ver;
                while (cur < end && ver.size() < 24 && (isDigit(*cur) || *cur == '.')) {
                    ver.push_back(static_cast<char>(*cur++));
                }
                if (ver.size() >= 4 && (ver.starts_with("1.") || ver.starts_with("26.")) && std::count(ver.begin(), ver.end(), '.') >= 1) {
                    return ver;
                }
            }
        }
    }
    return "unknown";
}

}
