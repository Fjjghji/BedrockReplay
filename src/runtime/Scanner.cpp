#include "Scanner.hpp"

#include "SignaturePatterns.hpp"
#include "VersionProfile.hpp"
#include "core/Runtime.hpp"
#include "core/memory/Rtti.hpp"

#include <bedrocktools/memory/Signatures.hpp>

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <link.h>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bedrockreplay::scanner {
namespace {

struct Segment {
    const std::uint8_t* start;
    std::size_t size;
};

using bedrocktools::memory::SignatureId;

constexpr std::array<SignatureId, 56> ActiveSignatures{
    SignatureId::VersionString,
    SignatureId::ReplayActorRenderDispatcherRender,
    SignatureId::ReplayLoadAllPackResources,
    SignatureId::ReplayLoadedResourceDtor,
    SignatureId::ReplayBlockCacheComponentData,
    SignatureId::ReplayLevelLoadBlockDefinitions,
    SignatureId::BlockDefinitionGroupRegisterBlocks,
    SignatureId::BlockDefinitionGroupDigestServerBlockProperties,
    SignatureId::BlockTypeRegistryFinalizeForRendering,
    SignatureId::GeometryGroupLoadModelPackFromStringSync,
    SignatureId::ReplayPacksInfoCollectKeys,
    SignatureId::ReplayResourceLocationCtor,
    SignatureId::ReplayMinEngineVersionFromString,
    SignatureId::ReplayInternedStringDtor,
    SignatureId::ReplayBlockFinalizeComponentStorage,
    SignatureId::ReplayLegacyBlockMaterialCtor,
    SignatureId::NormalTick,
    SignatureId::Time,
    SignatureId::SetTime,
    SignatureId::LevelInit,
    SignatureId::LevelDtor,
    SignatureId::ActorManagerList,
    SignatureId::ClientInstanceUpdate,
    SignatureId::ClientInstanceGetMinecraftGame,
    SignatureId::RenderLevel,
    SignatureId::ItemInHandRendererRenderFirstPerson,
    SignatureId::LevelRendererPlayerSetupCamera,
    SignatureId::FrustumCullerSetFromMatrix,
    SignatureId::LevelRendererCameraPreRenderUpdate,
    SignatureId::LevelRendererPlayerUpdateViewArea,
    SignatureId::ClientInstanceGetRenderCameraComponent,
    SignatureId::GetFov,
    SignatureId::LocalPlayerApplyTurnDelta,
    SignatureId::LocalPlayerSwing,
    SignatureId::ActorIsPlayer,
    SignatureId::ActorGetOrCreateUniqueID,
    SignatureId::ActorGetRuntimeID,
    SignatureId::LoopbackPacketSenderSendToServer,
    SignatureId::MinecraftPacketsCreatePacket,
    SignatureId::RenderChunkCoordinatorSetAllDirty,
    SignatureId::ResourcePacksInfoPacketHandle,
    SignatureId::ResourcePackStackPacketHandle,
    SignatureId::NetworkStatisticsPacketSentTo,
    SignatureId::NetworkStatisticsPacketReceivedFrom,
    SignatureId::MinecraftGameCanStartLocalServer,
    SignatureId::MinecraftGameStartLocalServerAsync,
    SignatureId::LevelSettingsDefaultCtor,
    SignatureId::LevelSettingsCopyCtor,
    SignatureId::LevelSettingsDtor,
    SignatureId::SubChunkSerialize,
    SignatureId::LevelChunkSerializeBiomes,
    SignatureId::LevelChunkSerializeBorderBlocks,
    SignatureId::LevelChunkSerializeBlockEntities,
    SignatureId::LevelChunkSerializeBlockEntitiesForSubChunk,
    SignatureId::LevelChunkPopulateHeightMapDataForSubChunkPacket,
    SignatureId::ScreenControllerHandleEvent,
};

std::array<std::atomic<std::uintptr_t>, bedrocktools::memory::SignatureCount> gAddresses{};
std::array<std::atomic<std::uint8_t>, bedrocktools::memory::SignatureCount> gAttempted{};
std::vector<Segment> gSegments;
std::mutex gMutex;

std::string_view basename(std::string_view path) {
    const auto position = path.find_last_of('/');
    return position == std::string_view::npos ? path : path.substr(position + 1U);
}

int collectSegments(dl_phdr_info* info, std::size_t, void* opaque) {
    if (!info || !info->dlpi_name) return 0;
    if (basename(info->dlpi_name) != "libminecraftpe.so") return 0;
    auto& segments = *static_cast<std::vector<Segment>*>(opaque);
    for (std::size_t index = 0; index < info->dlpi_phnum; ++index) {
        const auto& header = info->dlpi_phdr[index];
        if (header.p_type != PT_LOAD || (header.p_flags & PF_X) == 0 || (header.p_flags & PF_R) == 0 || header.p_memsz == 0) continue;
        segments.push_back({reinterpret_cast<const std::uint8_t*>(info->dlpi_addr + header.p_vaddr), static_cast<std::size_t>(header.p_memsz)});
    }
    return 1;
}

struct Pattern {
    std::size_t id{};
    std::vector<std::uint8_t> bytes;
    std::vector<bool> wildcards;
    std::size_t anchorOffset{};
    std::size_t anchorLength{};
};

unsigned hexDigit(char value) {
    if (value >= '0' && value <= '9') return static_cast<unsigned>(value - '0');
    if (value >= 'A' && value <= 'F') return static_cast<unsigned>(value - 'A' + 10);
    if (value >= 'a' && value <= 'f') return static_cast<unsigned>(value - 'a' + 10);
    return 16;
}

bool parsePatternText(std::size_t id, std::string_view text, Pattern& pattern) {
    pattern = Pattern{};
    pattern.id = id;
    std::size_t run = 0;
    while (!text.empty()) {
        while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
        if (text.empty()) break;
        const auto space = text.find(' ');
        const auto token = text.substr(0, space);
        if (token == "?" || token == "??") {
            pattern.bytes.push_back(0);
            pattern.wildcards.push_back(true);
            run = 0;
        } else {
            if (token.size() != 2) return false;
            const auto high = hexDigit(token[0]);
            const auto low = hexDigit(token[1]);
            if (high >= 16 || low >= 16) return false;
            pattern.bytes.push_back(static_cast<std::uint8_t>((high << 4) | low));
            pattern.wildcards.push_back(false);
            if (++run > pattern.anchorLength) {
                pattern.anchorLength = run;
                pattern.anchorOffset = pattern.bytes.size() - run;
            }
        }
        if (space == std::string_view::npos) break;
        text.remove_prefix(space + 1);
    }
    return pattern.anchorLength >= 3 && pattern.bytes.size() >= 8;
}

bool matches(const std::uint8_t* candidate, const Pattern& pattern) {
    for (std::size_t index = 0; index < pattern.bytes.size(); ++index) {
        if (!pattern.wildcards[index] && candidate[index] != pattern.bytes[index]) return false;
    }
    return true;
}

bool ensureSegmentsUnlocked() {
    if (!gSegments.empty()) return true;
    dl_iterate_phdr(collectSegments, &gSegments);
    return !gSegments.empty();
}

// Resolve direct directives ("rtti:TypeName:slot" or "rva:0x123456") from external profiles
std::uintptr_t resolveDirective(std::string_view text) {
    if (text.starts_with("rtti:")) {
        const auto rest = text.substr(5);
        const auto colon = rest.rfind(':');
        if (colon == std::string_view::npos) return 0;
        const auto typeName = rest.substr(0, colon);
        const std::string slotStr(rest.substr(colon + 1));
        char* endPtr = nullptr;
        const auto slot = static_cast<std::size_t>(std::strtoull(slotStr.c_str(), &endPtr, 10));
        if (!endPtr || *endPtr != '\0') return 0;
        void* fn = bedrocktools::core::rtti::virtualFunction(typeName, slot);
        return bedrocktools::core::rtti::isExecutableAddress(fn) ? reinterpret_cast<std::uintptr_t>(fn) : 0;
    }
    if (text.starts_with("rva:")) {
        const std::string rvaStr(text.substr(4));
        char* endPtr = nullptr;
        const int base = (rvaStr.starts_with("0x") || rvaStr.starts_with("0X")) ? 16 : 10;
        const auto rva = static_cast<std::uintptr_t>(std::strtoull(rvaStr.c_str(), &endPtr, base));
        if (!endPtr || *endPtr != '\0' || rva == 0) return 0;
        const auto libBase = bedrocktools::core::rtti::libraryBase();
        if (!libBase) return 0;
        const auto addr = libBase + rva;
        return bedrocktools::core::rtti::isExecutableAddress(reinterpret_cast<const void*>(addr)) ? addr : 0;
    }
    return 0;
}

void scanBatchUnlocked(const std::vector<Pattern>& patterns) {
    if (patterns.empty()) return;

    std::vector<std::uint8_t> matchesPerPattern(patterns.size(), 0U);
    std::vector<std::uintptr_t> firstMatch(patterns.size(), 0U);
    std::array<std::vector<std::size_t>, 256> buckets;
    for (std::size_t index = 0; index < patterns.size(); ++index) {
        const auto& pattern = patterns[index];
        buckets[pattern.bytes[pattern.anchorOffset]].push_back(index);
    }

    for (const auto& segment : gSegments) {
        const auto* begin = segment.start;
        const auto* end = segment.start + segment.size;
        for (const auto* anchor = begin; anchor < end; ++anchor) {
            const auto& bucket = buckets[*anchor];
            if (bucket.empty()) continue;
            for (const auto index : bucket) {
                const auto& pattern = patterns[index];
                if (static_cast<std::size_t>(end - anchor) < pattern.anchorLength) continue;
                if (std::memcmp(anchor, pattern.bytes.data() + pattern.anchorOffset, pattern.anchorLength) != 0) continue;
                if (static_cast<std::size_t>(anchor - begin) < pattern.anchorOffset) continue;
                const auto* candidate = anchor - pattern.anchorOffset;
                if ((reinterpret_cast<std::uintptr_t>(candidate) & 3U) != 0) continue;
                if (static_cast<std::size_t>(end - candidate) < pattern.bytes.size() || !matches(candidate, pattern)) continue;
                if (matchesPerPattern[index] < 0xFFU) ++matchesPerPattern[index];
                if (matchesPerPattern[index] == 1U) firstMatch[index] = reinterpret_cast<std::uintptr_t>(candidate);
            }
        }
    }

    for (std::size_t index = 0; index < patterns.size(); ++index) {
        if (matchesPerPattern[index] == 1U) {
            const auto id = patterns[index].id;
            if (gAddresses[id].load(std::memory_order_relaxed) == 0) {
                gAddresses[id].store(firstMatch[index], std::memory_order_relaxed);
            }
        }
    }
}

bool resolveSelectedUnlocked(const std::vector<std::size_t>& ids, bool reportDiagnostics) {
    if (!ensureSegmentsUnlocked()) return false;

    auto& runtime = bedrocktools::core::Runtime::get();
    auto& profile = bedrockreplay::compat::VersionProfile::get();
    profile.initialize(runtime.resourceDirectory(), runtime.configDirectory());
    const auto runtimeOffsets = profile.offsets();

    std::vector<std::size_t> pendingIds;
    pendingIds.reserve(ids.size());
    for (const auto id : ids) {
        if (id >= gAddresses.size() || gAttempted[id].load(std::memory_order_acquire)) continue;
        pendingIds.push_back(id);
    }
    if (pendingIds.empty()) return true;

    // Pass 0: External profile overrides (rtti:, rva:, or custom byte patterns)
    std::vector<Pattern> overridePatterns;
    for (const auto id : pendingIds) {
        const auto sigId = static_cast<SignatureId>(id);
        const auto overrides = profile.signatureOverrides(sigId);
        for (const auto& text : overrides) {
            if (const auto direct = resolveDirective(text); direct != 0) {
                gAddresses[id].store(direct, std::memory_order_relaxed);
                break;
            }
            Pattern parsed;
            if (parsePatternText(id, text, parsed)) {
                overridePatterns.push_back(std::move(parsed));
            }
        }
    }
    scanBatchUnlocked(overridePatterns);

    // Pass 1: Built-in ScreenController RTTI fast-path + primary byte patterns
    std::vector<Pattern> primaryPatterns;
    primaryPatterns.reserve(pendingIds.size());
    for (const auto id : pendingIds) {
        if (gAddresses[id].load(std::memory_order_relaxed) != 0) continue;
        const auto& spec = SignaturePatterns[id];
        if (spec.id == SignatureId::ScreenControllerHandleEvent) {
            void* fn = bedrocktools::core::rtti::virtualFunction(
                "16ScreenController", runtimeOffsets.screenControllerHandleEventSlot);
            if (bedrocktools::core::rtti::isExecutableAddress(fn)) {
                gAddresses[id].store(reinterpret_cast<std::uintptr_t>(fn), std::memory_order_relaxed);
                continue;
            }
        }
        Pattern parsed;
        if (!spec.primary.empty() && parsePatternText(id, spec.primary, parsed)) {
            primaryPatterns.push_back(std::move(parsed));
        }
    }
    scanBatchUnlocked(primaryPatterns);

    // Pass 2: Multi-version wildcarded fallback patterns for any unresolved signatures
    std::vector<Pattern> fallbackPatterns;
    for (const auto id : pendingIds) {
        if (gAddresses[id].load(std::memory_order_relaxed) != 0) continue;
        const auto& spec = SignaturePatterns[id];
        Pattern parsed;
        if (!spec.fallback.empty() && parsePatternText(id, spec.fallback, parsed)) {
            fallbackPatterns.push_back(std::move(parsed));
        }
    }
    scanBatchUnlocked(fallbackPatterns);

    // Pass 3: RTTI vtable fallback (e.g., ClientInstanceGetMinecraftGame, ScreenControllerHandleEvent, LevelInit, LevelDtor)
    for (const auto id : pendingIds) {
        if (gAddresses[id].load(std::memory_order_relaxed) != 0) continue;
        const auto& spec = SignaturePatterns[id];
        if (!spec.rttiType.empty()) {
            std::size_t slot = spec.rttiSlot;
            if (spec.id == SignatureId::ScreenControllerHandleEvent) {
                slot = runtimeOffsets.screenControllerHandleEventSlot;
            } else if (spec.id == SignatureId::ClientInstanceGetMinecraftGame) {
                slot = runtimeOffsets.clientInstanceGetMinecraftGameSlot;
            }
            void* fn = bedrocktools::core::rtti::virtualFunction(spec.rttiType, slot);
            if (bedrocktools::core::rtti::isExecutableAddress(fn)) {
                gAddresses[id].store(reinterpret_cast<std::uintptr_t>(fn), std::memory_order_relaxed);
            }
        }
    }

    // Pass 4: Structural multi-version fallbacks (immune to vtable slot shifts & Clang register reallocation)
    const auto readInsn = [](std::uintptr_t addr) -> std::uint32_t {
        std::uint32_t v{};
        std::memcpy(&v, reinterpret_cast<const void*>(addr), sizeof(v));
        return v;
    };
    const auto inAnySegment = [](std::uintptr_t addr, std::size_t bytes) -> bool {
        for (const auto& seg : gSegments) {
            const auto sb = reinterpret_cast<std::uintptr_t>(seg.start);
            if (addr >= sb && bytes <= seg.size && addr - sb <= seg.size - bytes) return true;
        }
        return false;
    };

    // 4a-0. LevelInit from LevelDtor vtable[0] -> scan slots [2..12] for multi-arg Level::initialize
    constexpr auto kLevelInitId = static_cast<std::size_t>(SignatureId::LevelInit);
    constexpr auto kLevelDtorId = static_cast<std::size_t>(SignatureId::LevelDtor);
    if (gAddresses[kLevelInitId].load(std::memory_order_relaxed) == 0) {
        const auto dtorAddr = gAddresses[kLevelDtorId].load(std::memory_order_relaxed);
        if (dtorAddr != 0) {
            if (auto** vt = bedrocktools::core::rtti::vtableFromEntry(reinterpret_cast<const void*>(dtorAddr))) {
                std::uintptr_t bestInit = 0;
                int bestScore = 0;
                for (std::size_t slot = 2; slot <= 12; ++slot) {
                    void* fn = vt[slot];
                    if (!bedrocktools::core::rtti::isExecutableAddress(fn)) break;
                    const auto addr = reinterpret_cast<std::uintptr_t>(fn);
                    if (!inAnySegment(addr, 96)) continue;
                    bool hasTpidr = false;
                    bool hasX6 = false;
                    int argMoves = 0;
                    for (std::size_t i = 0; i < 24; ++i) {
                        const auto insn = readInsn(addr + i * 4);
                        if ((insn & 0xFFFFFFE0u) == 0xD53BD040u) hasTpidr = true;
                        if ((insn & 0xFFFFFFE0u) == 0xAA0603E0u) hasX6 = true;
                        if ((insn & 0xFFE0FFE0u) == 0xAA0003E0u && ((insn >> 16) & 0x1Fu) <= 6u) ++argMoves;
                    }
                    if (hasTpidr && argMoves >= 4) {
                        const int score = argMoves * 2 + (hasX6 ? 4 : 0) + (slot == 2 ? 1 : 0);
                        if (score > bestScore) {
                            bestScore = score;
                            bestInit = addr;
                        }
                    }
                }
                if (bestInit != 0) {
                    gAddresses[kLevelInitId].store(bestInit, std::memory_order_relaxed);
                }
            }
        }
    }

    // 4a-1. LoopbackPacketSenderSendToServer from zero-RTTI LoopbackPacketSender vtable[5]
    constexpr auto kSendToServerId = static_cast<std::size_t>(SignatureId::LoopbackPacketSenderSendToServer);
    if (gAddresses[kSendToServerId].load(std::memory_order_relaxed) == 0) {
        if (auto** vt = bedrocktools::core::rtti::loopbackPacketSenderVtable()) {
            void* fn = vt[5];
            if (bedrocktools::core::rtti::isExecutableAddress(fn)) {
                gAddresses[kSendToServerId].store(reinterpret_cast<std::uintptr_t>(fn), std::memory_order_relaxed);
            }
        }
    }

    // 4a. MinecraftGameStartLocalServerAsync:
    //     Scan full executable segment for direct BL xref to already-resolved MinecraftGameCanStartLocalServer
    //     (scored by X8/TBZ/CBZ + proximity), then fall back to adjacent vtable slot & 13MinecraftGame vtable scan.
    constexpr auto kStartLocalId = static_cast<std::size_t>(SignatureId::MinecraftGameStartLocalServerAsync);
    if (gAddresses[kStartLocalId].load(std::memory_order_relaxed) == 0) {
        const auto canStartAddr = gAddresses[static_cast<std::size_t>(SignatureId::MinecraftGameCanStartLocalServer)].load(std::memory_order_relaxed);
        if (canStartAddr != 0) {
            for (const auto& seg : gSegments) {
                const auto sb = reinterpret_cast<std::uintptr_t>(seg.start);
                const auto se = sb + seg.size;
                if (canStartAddr < sb || canStartAddr >= se) continue;
                std::uintptr_t bestFn = 0;
                int bestScore = -1;
                std::uintptr_t bestDist = std::numeric_limits<std::uintptr_t>::max();
                for (std::uintptr_t pc = sb; pc + 8 <= se; pc += 4) {
                    const auto insn = readInsn(pc);
                    if ((insn & 0xFC000000u) != 0x94000000u) continue; // BL
                    const auto signedImm26 = static_cast<std::int32_t>(insn << 6) >> 6;
                    const auto target = static_cast<std::uintptr_t>(
                        static_cast<std::int64_t>(pc) + static_cast<std::int64_t>(signedImm26) * 4);
                    if (target != canStartAddr) continue;
                    // Check if next instruction tests W0 (TBZ/TBNZ/CBZ/CBNZ W0)
                    const auto next = readInsn(pc + 4);
                    const bool testsW0 = ((next & 0xFF00001Fu) == 0x36000000u) || ((next & 0xFF00001Fu) == 0x37000000u)
                        || ((next & 0xFF00001Fu) == 0x34000000u) || ((next & 0xFF00001Fu) == 0x35000000u);
                    // Walk backwards up to 96 instructions to find function prologue
                    bool hasX8 = false;
                    bool hasTpidr = false;
                    for (std::size_t back = 1; back <= 96 && pc >= sb + back * 4; ++back) {
                        const auto p = pc - back * 4;
                        const auto prev = readInsn(p);
                        if ((prev & 0xFFFFFFE0u) == 0xAA0803E0u) hasX8 = true;
                        if ((prev & 0xFFFFFFE0u) == 0xD53BD040u) hasTpidr = true;
                        const bool isStpPre = (prev & 0xFFC07FFFu) == 0xA9807BFDu;
                        const bool isSubSp = (prev & 0xFF8003FFu) == 0xD10003FFu
                            && p + 4 < se
                            && (readInsn(p + 4) & 0xFFC07FFFu) == 0xA9007BFDu;
                        if (isStpPre || isSubSp) {
                            const int score = (hasX8 ? 4 : 0) + (testsW0 ? 2 : 0) + (hasTpidr ? 1 : 0);
                            const auto dist = (p > canStartAddr) ? (p - canStartAddr) : (canStartAddr - p);
                            if (score > bestScore || (score == bestScore && dist < bestDist)) {
                                bestScore = score;
                                bestDist = dist;
                                bestFn = p;
                            }
                            break;
                        }
                    }
                }
                if (bestFn != 0) {
                    gAddresses[kStartLocalId].store(bestFn, std::memory_order_relaxed);
                }
                break;
            }
        }
    }
    if (gAddresses[kStartLocalId].load(std::memory_order_relaxed) == 0) {
        if (auto** vt = bedrocktools::core::rtti::vtable("13MinecraftGame")) {
            std::uintptr_t matched = 0;
            int matchCount = 0;
            for (std::size_t slot = 0; slot < 360; ++slot) {
                void* fn = vt[slot];
                if (!bedrocktools::core::rtti::isExecutableAddress(fn)) break;
                const auto addr = reinterpret_cast<std::uintptr_t>(fn);
                if (!inAnySegment(addr, 128)) continue;
                bool hasTpidr = false;
                bool hasX8 = false;
                bool hasW6 = false;
                bool hasTbzW0 = false;
                int argMoves = 0;
                for (std::size_t i = 0; i < 32; ++i) {
                    const auto insn = readInsn(addr + i * 4);
                    if ((insn & 0xFFFFFFE0u) == 0xD53BD040u) hasTpidr = true;
                    if ((insn & 0xFFFFFFE0u) == 0xAA0803E0u) hasX8 = true;
                    if ((insn & 0xFFFFFFE0u) == 0x2A0603E0u) hasW6 = true;
                    if ((insn & 0xFFE0FFE0u) == 0xAA0003E0u && ((insn >> 16) & 0x1Fu) <= 5u) ++argMoves;
                    if ((insn & 0xFFF8001Fu) == 0x36000000u) hasTbzW0 = true;
                }
                if (hasTpidr && hasX8 && hasW6 && argMoves >= 4 && hasTbzW0) {
                    matched = addr;
                    ++matchCount;
                }
            }
            if (matchCount == 1 && matched != 0) {
                gAddresses[kStartLocalId].store(matched, std::memory_order_relaxed);
            }
        }
    }

    // 4b. LevelChunkSerializeBiomes: proximity scan around LevelChunkSerializeBorderBlocks / BlockEntities
    constexpr auto kBiomesId = static_cast<std::size_t>(SignatureId::LevelChunkSerializeBiomes);
    if (gAddresses[kBiomesId].load(std::memory_order_relaxed) == 0) {
        std::uintptr_t anchor = gAddresses[static_cast<std::size_t>(SignatureId::LevelChunkSerializeBorderBlocks)].load(std::memory_order_relaxed);
        if (anchor == 0) {
            anchor = gAddresses[static_cast<std::size_t>(SignatureId::LevelChunkSerializeBlockEntities)].load(std::memory_order_relaxed);
        }
        if (anchor != 0) {
            for (const auto& seg : gSegments) {
                const auto sb = reinterpret_cast<std::uintptr_t>(seg.start);
                const auto se = sb + seg.size;
                if (anchor < sb || anchor >= se) continue;
                constexpr std::uintptr_t kWindow = 0x100000;
                const auto scanStart = (anchor > sb + kWindow) ? ((anchor - kWindow) & ~std::uintptr_t{3}) : sb;
                const auto scanEnd = (se - anchor > kWindow) ? ((anchor + kWindow) & ~std::uintptr_t{3}) : se;
                std::uintptr_t bestAddr = 0;
                std::uintptr_t bestDist = std::numeric_limits<std::uintptr_t>::max();
                int matchCount = 0;
                for (std::uintptr_t p = scanStart; p + 96 <= scanEnd; p += 4) {
                    const auto i0 = readInsn(p);
                    const bool isSubSp = (i0 & 0xFF8003FFu) == 0xD10003FFu;
                    const bool isStpPre = (i0 & 0xFFC07FFFu) == 0xA9807BFDu;
                    if (!isSubSp && !isStpPre) continue;
                    bool hasTpidr = false;
                    bool hasMovX1 = false;
                    bool hasCbz = false;
                    bool hasCmpBeq = false;
                    int ldrX0Count = 0;
                    for (std::size_t k = 1; k < 28; ++k) {
                        const auto insn = readInsn(p + k * 4);
                        if ((insn & 0xFFFFFFE0u) == 0xD53BD040u) hasTpidr = true;
                        else if ((insn & 0xFFFFFFE0u) == 0xAA0103E0u) hasMovX1 = true;
                        else if ((insn & 0xFF000000u) == 0x34000000u) hasCbz = true;
                        else if ((insn & 0xFFC003E0u) == 0xF9400000u) ++ldrX0Count;
                        else if ((insn & 0xFFE0FC1Fu) == 0xEB00001Fu && k + 1 < 28 &&
                                 (readInsn(p + (k + 1) * 4) & 0xFF00001Fu) == 0x54000000u) {
                            hasCmpBeq = true;
                        }
                    }
                    if (hasTpidr && hasMovX1 && hasCbz && ldrX0Count >= 2 && hasCmpBeq) {
                        const auto dist = (p > anchor) ? (p - anchor) : (anchor - p);
                        if (dist < bestDist) {
                            bestDist = dist;
                            bestAddr = p;
                        }
                        ++matchCount;
                    }
                }
                if (matchCount >= 1 && matchCount <= 8 && bestAddr != 0) {
                    gAddresses[kBiomesId].store(bestAddr, std::memory_order_relaxed);
                }
                break;
            }
        }
    }

    std::size_t resolvedCount = 0;
    std::vector<SignatureId> missingRequired;
    std::vector<SignatureId> missingOptional;
    bool allRequiredOk = true;
    for (const auto id : pendingIds) {
        const auto address = gAddresses[id].load(std::memory_order_relaxed);
        gAttempted[id].store(1U, std::memory_order_release);
        if (address != 0) {
            ++resolvedCount;
        } else {
            const auto& spec = SignaturePatterns[id];
            if (spec.required) {
                missingRequired.push_back(spec.id);
                allRequiredOk = false;
            } else {
                missingOptional.push_back(spec.id);
            }
        }
    }

    if (reportDiagnostics) {
        profile.writeDiagnostics(resolvedCount, pendingIds.size(), missingRequired, missingOptional);
    }
    return allRequiredOk;
}

void clearResolvedUnlocked() {
    for (auto& attempted : gAttempted) attempted.store(0, std::memory_order_release);
    for (auto& address : gAddresses) address.store(0, std::memory_order_relaxed);
    gSegments.clear();
}

} // namespace

bool resolveAll() {
    std::scoped_lock lock(gMutex);
    clearResolvedUnlocked();
    std::vector<std::size_t> ids;
    ids.reserve(ActiveSignatures.size());
    for (const auto id : ActiveSignatures) ids.push_back(static_cast<std::size_t>(id));
    const bool success = resolveSelectedUnlocked(ids, true);
    if (!success) clearResolvedUnlocked();
    return success;
}

std::uintptr_t resolve(std::size_t id) {
    if (id >= gAddresses.size()) return 0;
    if (gAttempted[id].load(std::memory_order_acquire)) {
        return gAddresses[id].load(std::memory_order_relaxed);
    }
    std::scoped_lock lock(gMutex);
    if (!gAttempted[id].load(std::memory_order_acquire)) {
        const std::vector<std::size_t> ids{id};
        resolveSelectedUnlocked(ids, false);
    }
    return gAddresses[id].load(std::memory_order_relaxed);
}

void clearResolved() {
    std::scoped_lock lock(gMutex);
    clearResolvedUnlocked();
}

} // namespace bedrockreplay::scanner
