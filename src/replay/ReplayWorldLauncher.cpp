#include "ReplayWorldLauncher.hpp"

#include "ReplayRuntime.hpp"
#include "ReplayWorldSettings.hpp"
#include "core/Runtime.hpp"
#include "core/memory/Rtti.hpp"
#include "runtime/VersionProfile.hpp"
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/client/ClientInstance.hpp>

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <set>
#include <string_view>
#include <vector>

namespace bedrocktools::replay {
namespace {

struct alignas(16) ContentIdentityStorage {
    std::array<std::byte, 0x40> bytes{};
};

struct alignas(16) AsyncVoidStorage {
    std::array<std::byte, 0x40> bytes{};
    AsyncVoidStorage() = default;
    AsyncVoidStorage(const AsyncVoidStorage&) = delete;
    AsyncVoidStorage& operator=(const AsyncVoidStorage&) = delete;
    ~AsyncVoidStorage() {}
};

std::atomic<std::uint64_t> launchCounter{0};
constexpr std::string_view ReplayLevelPrefix = "__playback_replay_world__";
constexpr std::uint32_t CleanupGraceTicks = 60;
constexpr std::uint32_t CleanupPollInterval = 20;
constexpr std::uint32_t StoragePollInterval = 20;

struct OpenWorldLocation {
    std::filesystem::path root;
    std::filesystem::path world;
};

std::optional<OpenWorldLocation> openWorldLocation(std::filesystem::path path) {
    if (!path.is_absolute()) return std::nullopt;
    path = path.lexically_normal();
    for (int depth = 0; depth < 16 && !path.empty(); ++depth) {
        const auto parent = path.parent_path();
        if (parent.filename() == "minecraftWorlds" && !path.filename().empty()) {
            return OpenWorldLocation{parent, path};
        }
        if (parent.empty() || parent == path) break;
        path = parent;
    }
    return std::nullopt;
}

void appendWorldRoots(const std::filesystem::path& seed, std::vector<std::filesystem::path>& roots,
                      std::set<std::string>& seen) {
    auto cursor = seed;
    for (int depth = 0; depth < 16 && !cursor.empty(); ++depth) {
        const std::array<std::filesystem::path, 3> candidates{
            cursor.filename() == "minecraftWorlds" ? cursor : std::filesystem::path{},
            cursor / "minecraftWorlds",
            cursor / "games" / "com.mojang" / "minecraftWorlds"
        };
        for (const auto& candidate : candidates) {
            if (candidate.empty()) continue;
            const auto normalized = candidate.lexically_normal();
            if (seen.insert(normalized.string()).second) roots.push_back(normalized);
        }
        const auto parent = cursor.parent_path();
        if (parent.empty() || parent == cursor) break;
        cursor = parent;
    }
}

std::vector<std::filesystem::path> replayWorldRoots() {
    std::vector<std::filesystem::path> roots;
    std::set<std::string> seen;
    appendWorldRoots(bedrocktools::core::Runtime::get().configDirectory(), roots, seen);
    appendWorldRoots(bedrocktools::core::Runtime::get().resourceDirectory(), roots, seen);
    std::error_code error;
    const auto current = std::filesystem::current_path(error);
    if (!error) appendWorldRoots(current, roots, seen);
    if (const char* home = std::getenv("HOME"); home && *home) {
        appendWorldRoots(std::filesystem::path(home), roots, seen);
    }
    return roots;
}

bool validReplayWorldTarget(const std::filesystem::path& target) {
    return target.parent_path().filename() == "minecraftWorlds"
        && target.filename().string().starts_with(ReplayLevelPrefix);
}

bool validReplayWorldTarget(const std::filesystem::path& target, std::string_view levelId) {
    return validReplayWorldTarget(target) && target.filename() == levelId;
}

bool pathExists(const std::filesystem::path& path) {
    std::error_code error;
    return std::filesystem::exists(std::filesystem::symlink_status(path, error)) && !error;
}

bool removeReplayWorld(const std::filesystem::path& target) {
    if (!validReplayWorldTarget(target)) return false;
    std::error_code error;
    const auto status = std::filesystem::symlink_status(target, error);
    if (error || !std::filesystem::exists(status)) return false;
    if (std::filesystem::is_symlink(status)) {
        return std::filesystem::remove(target, error) && !error;
    }
    if (!std::filesystem::is_directory(status)) return false;
    std::filesystem::remove_all(target, error);
    return !error && !std::filesystem::exists(target, error);
}

void* getMinecraftGame(bedrocktools::sdk::ClientInstance* client, std::uintptr_t getterAddress) {
    if (!client || !getterAddress) return nullptr;
    using GetterFn = void*(*)(bedrocktools::sdk::ClientInstance*);
    return reinterpret_cast<GetterFn>(getterAddress)(client);
}

bool isExpectedMinecraftGame(void* candidate) {
    const auto candidateAddress = reinterpret_cast<std::uintptr_t>(candidate);
    if (candidateAddress < 0x10000 ||
        (candidateAddress & (alignof(void*) - 1)) != 0) {
        return false;
    }
    if (bedrocktools::core::rtti::vtable("13MinecraftGame") != nullptr) {
        return bedrocktools::core::rtti::isInstance(candidate, "13MinecraftGame");
    }
    // Fallback when RTTI name differs across versions: verify live vtable[0] is executable
    void** vt = *reinterpret_cast<void***>(candidate);
    const auto vtAddr = reinterpret_cast<std::uintptr_t>(vt);
    if (vtAddr < 0x10000 || (vtAddr & (alignof(void*) - 1)) != 0) return false;
    return bedrocktools::core::rtti::isExecutableAddress(vt[0]);
}

std::uintptr_t resolveStartLocalServerFromLiveGame(void* game, std::uintptr_t canStartAddress, int* outSlot = nullptr, int* outScore = nullptr) {
    if (!game) return 0;
    void** vt = *reinterpret_cast<void***>(game);
    if (!vt) return 0;
    const auto readInsn = [](std::uintptr_t addr) -> std::uint32_t {
        std::uint32_t v{};
        std::memcpy(&v, reinterpret_cast<const void*>(addr), sizeof(v));
        return v;
    };
    std::uintptr_t bestAddr = 0;
    int bestScore = 0;
    int bestSlot = -1;
    for (std::size_t slot = 0; slot < 360; ++slot) {
        void* fn = vt[slot];
        if (!bedrocktools::core::rtti::isExecutableAddress(fn)) break;
        const auto addr = reinterpret_cast<std::uintptr_t>(fn);
        bool hasTpidr = false;
        bool hasX8 = false;
        bool hasW6 = false;
        bool hasTbzW0 = false;
        bool callsCanStart = false;
        unsigned argMask = 0;
        for (std::size_t i = 0; i < 48; ++i) {
            const auto pc = addr + i * 4;
            const auto insn = readInsn(pc);
            if ((insn & 0xFFFFFFE0u) == 0xD53BD040u) hasTpidr = true;
            if ((insn & 0xFFFFFFE0u) == 0xAA0803E0u) hasX8 = true;
            if ((insn & 0xFFFFFFE0u) == 0x2A0603E0u || (insn & 0xFFFFFFE0u) == 0xAA0603E0u) hasW6 = true;
            if ((insn & 0xFFE0FFE0u) == 0xAA0003E0u) {
                const unsigned rm = (insn >> 16) & 0x1Fu;
                if (rm <= 5u) argMask |= (1u << rm);
            }
            if ((insn & 0xFFF8001Fu) == 0x36000000u || (insn & 0xFF00001Fu) == 0x34000000u) hasTbzW0 = true;
            if (canStartAddress && (insn & 0xFC000000u) == 0x94000000u) {
                const auto signedImm26 = static_cast<std::int32_t>(insn << 6) >> 6;
                const auto target = static_cast<std::uintptr_t>(
                    static_cast<std::int64_t>(pc) + static_cast<std::int64_t>(signedImm26) * 4);
                if (target == canStartAddress) callsCanStart = true;
            }
        }
        int distinctArgs = 0;
        for (unsigned b = 0; b < 6; ++b) if (argMask & (1u << b)) ++distinctArgs;
        if (callsCanStart || (hasX8 && hasW6 && distinctArgs >= 5)) {
            const int score = (callsCanStart ? 50 : 0) + distinctArgs * 3 + (hasX8 ? 8 : 0)
                + (hasW6 ? 4 : 0) + (hasTbzW0 ? 4 : 0) + (hasTpidr ? 2 : 0);
            if (score > bestScore) {
                bestScore = score;
                bestAddr = addr;
                bestSlot = static_cast<int>(slot);
            }
        }
    }
    if (outSlot) *outSlot = bestSlot;
    if (outScore) *outScore = bestScore;
    return bestAddr;
}

}

ReplayWorldLauncher& ReplayWorldLauncher::get() {
    static ReplayWorldLauncher launcher;
    return launcher;
}

bool ReplayWorldLauncher::canLaunch() const {
    auto* client = clientInstance();
    if (!client || client->localPlayer()) return false;
    const auto getterAddress = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ClientInstanceGetMinecraftGame);
    const auto canStartAddress = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::MinecraftGameCanStartLocalServer);
    if (!getterAddress || !canStartAddress) return false;
    auto* game = getMinecraftGame(client, getterAddress);
    if (!isExpectedMinecraftGame(game)) return false;
    auto startAddress = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::MinecraftGameStartLocalServerAsync);
    if (!startAddress) startAddress = resolveStartLocalServerFromLiveGame(game, canStartAddress);
    if (!startAddress) return false;
    using CanStartFn = bool(*)(void*);
    return reinterpret_cast<CanStartFn>(canStartAddress)(game);
}

std::string ReplayWorldLauncher::makeLevelId() const {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const auto ticks = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count());
    const auto serial = launchCounter.fetch_add(1, std::memory_order_relaxed) + 1;
    return "__playback_replay_world__" + std::to_string(ticks) + "_" + std::to_string(serial);
}

bool ReplayWorldLauncher::launch() {
    const auto mcVer = bedrockreplay::compat::VersionProfile::get().detectedVersion();
    auto* client = clientInstance();
    if (!client) {
        mStatus = "Клиент Minecraft недоступен";
        return false;
    }
    if (client->localPlayer()) {
        mStatus = "Выйдите в главное меню перед открытием повтора";
        return false;
    }
    if (!ReplayWorldSettings::get().prepareFresh()) {
        mStatus = "Не удалось подготовить настройки мира повтора (MC " + mcVer + ")";
        return false;
    }
    const void* settings = ReplayWorldSettings::get().data();
    if (!settings) {
        mStatus = "Настройки мира повтора недоступны в этой сессии";
        return false;
    }
    const auto getterAddress = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ClientInstanceGetMinecraftGame);
    if (!getterAddress) {
        mStatus = "Не найдена сигнатура ClientInstance (MC " + mcVer + ")";
        return false;
    }
    const auto canStartAddress = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::MinecraftGameCanStartLocalServer);
    if (!canStartAddress) {
        mStatus = "Не найдены функции локального сервера (MC " + mcVer + ")";
        return false;
    }
    auto* game = getMinecraftGame(client, getterAddress);
    if (!game) {
        mStatus = "Не удалось получить объект MinecraftGame";
        return false;
    }
    if (!isExpectedMinecraftGame(game)) {
        mStatus = "Проверка vtable MinecraftGame не пройдена (MC " + mcVer + ")";
        return false;
    }
    int resolvedSlot = -1;
    int resolvedScore = 0;
    auto startAddress = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::MinecraftGameStartLocalServerAsync);
    if (!startAddress) startAddress = resolveStartLocalServerFromLiveGame(game, canStartAddress, &resolvedSlot, &resolvedScore);
    if (!startAddress) {
        mStatus = "Не найдена StartLocalServerAsync в vtable MinecraftGame (MC " + mcVer + ")";
        return false;
    }
    ReplayRuntime::rearmCrashLogger();
    bedrockreplay::compat::VersionProfile::get().appendDiagnosticLine(
        "[Trace] Launch: slot=" + std::to_string(resolvedSlot) + " score=" + std::to_string(resolvedScore));
    using CanStartFn = bool(*)(void*);
    if (!reinterpret_cast<CanStartFn>(canStartAddress)(game)) {
        mStatus = "Minecraft ещё не готов к запуску мира повтора";
        return false;
    }

    // Auto-detect ARM64 parameter ABI of startLocalServerAsync from its live prologue:
    // - 1.26.62/1.26.66: (game, levelId, levelName, contentIdentity, settings, launchContext [X5], startIntent [W6])
    // - 1.26.70+:        (game, levelId, levelName, contentIdentity, settings, flags/intent [W5], launchContext [X6], [W7])
    bool x6IsPointer = false;
    {
        for (std::size_t i = 0; i < 32; ++i) {
            std::uint32_t insn{};
            std::memcpy(&insn, reinterpret_cast<const void*>(startAddress + i * 4), sizeof(insn));
            if ((insn & 0xFFFFFFE0u) == 0xAA0603E0u) {
                x6IsPointer = true;
                break;
            }
            if ((insn & 0xFFFFFFE0u) == 0x2A0603E0u) {
                x6IsPointer = false;
                break;
            }
        }
        bedrockreplay::compat::VersionProfile::get().appendDiagnosticLine(
            "[Trace] Launch: x6IsPointer=" + std::to_string(x6IsPointer));
    }

    mLevelId = makeLevelId();
    mActiveWorldPath.clear();
    mStoragePollTicks = 0;
    mOrphanCleanupPending = true;
    const std::string levelName = "Повтор";
    ContentIdentityStorage contentIdentity;
    alignas(16) std::array<void*, 8> launchContext{};
    if (x6IsPointer) {
        using StartFnV2 = AsyncVoidStorage(*)(
            void*, const std::string&, const std::string&, const ContentIdentityStorage&,
            const void*, int, void**, int);
        [[maybe_unused]] auto result = reinterpret_cast<StartFnV2>(startAddress)(
            game,
            mLevelId,
            levelName,
            contentIdentity,
            settings,
            0,
            launchContext.data(),
            0
        );
    } else {
        using StartFn = AsyncVoidStorage(*)(
            void*, const std::string&, const std::string&, const ContentIdentityStorage&,
            const void*, void**, int);
        [[maybe_unused]] auto result = reinterpret_cast<StartFn>(startAddress)(
            game,
            mLevelId,
            levelName,
            contentIdentity,
            settings,
            launchContext.data(),
            0
        );
    }
    bedrockreplay::compat::VersionProfile::get().appendDiagnosticLine("[Trace] Launch: StartFn OK");
    mStatus = "Запуск мира повтора";
    return true;
}

void ReplayWorldLauncher::rememberWorldRoot(const std::filesystem::path& root) {
    if (root.filename() != "minecraftWorlds") return;
    const auto normalized = root.lexically_normal();
    if (std::find(mKnownWorldRoots.begin(), mKnownWorldRoots.end(), normalized) == mKnownWorldRoots.end()) {
        mKnownWorldRoots.push_back(normalized);
        mOrphanCleanupPending = true;
    }
}

void ReplayWorldLauncher::scanOpenWorldStorage() {
    std::error_code error;
    const std::filesystem::path descriptors("/proc/self/fd");
    std::filesystem::directory_iterator entry(
        descriptors,
        std::filesystem::directory_options::skip_permission_denied,
        error
    );
    const std::filesystem::directory_iterator end;
    while (!error && entry != end) {
        std::error_code linkError;
        const auto target = std::filesystem::read_symlink(entry->path(), linkError);
        if (!linkError && !target.empty()
            && target.string().find(" (deleted)") == std::string::npos) {
            if (const auto location = openWorldLocation(target)) {
                rememberWorldRoot(location->root);
                if (mLevelId.starts_with(ReplayLevelPrefix)
                    && validReplayWorldTarget(location->world, mLevelId)) {
                    mActiveWorldPath = location->world.lexically_normal();
                }
            }
        }
        entry.increment(error);
    }
}

void ReplayWorldLauncher::observeWorldStorage() {
    auto* client = clientInstance();
    if (!client || !client->localPlayer()) {
        mStoragePollTicks = 0;
        return;
    }
    if (++mStoragePollTicks < StoragePollInterval) return;
    mStoragePollTicks = 0;
    scanOpenWorldStorage();
}

void ReplayWorldLauncher::scheduleCleanup() {
    if (!mLevelId.starts_with(ReplayLevelPrefix)) return;

    scanOpenWorldStorage();
    const auto found = std::find_if(mPendingCleanup.begin(), mPendingCleanup.end(), [&](const auto& pending) {
        return pending.levelId == mLevelId;
    });
    if (found == mPendingCleanup.end()) {
        mPendingCleanup.push_back(PendingCleanup{mLevelId, mActiveWorldPath, CleanupGraceTicks});
    } else if (found->worldPath.empty() && !mActiveWorldPath.empty()) {
        found->worldPath = mActiveWorldPath;
    }
    mActiveWorldPath.clear();
    mCleanupPollTicks = 0;
    mOrphanCleanupPending = true;
}

void ReplayWorldLauncher::cleanupExitedWorlds() {
    auto* client = clientInstance();
    if (!client || client->localPlayer()) return;
    for (auto& pending : mPendingCleanup) {
        if (pending.graceTicks > 0) --pending.graceTicks;
    }
    if (++mCleanupPollTicks < CleanupPollInterval) return;
    mCleanupPollTicks = 0;
    auto roots = replayWorldRoots();
    std::set<std::string> seen;
    for (const auto& root : roots) seen.insert(root.lexically_normal().string());
    for (const auto& root : mKnownWorldRoots) {
        const auto normalized = root.lexically_normal();
        if (seen.insert(normalized.string()).second) roots.push_back(normalized);
    }

    for (auto pending = mPendingCleanup.begin(); pending != mPendingCleanup.end();) {
        if (pending->graceTicks != 0) {
            ++pending;
            continue;
        }
        bool removed = false;
        if (!pending->worldPath.empty()
            && validReplayWorldTarget(pending->worldPath, pending->levelId)) {
            removed = !pathExists(pending->worldPath) || removeReplayWorld(pending->worldPath);
        }
        if (!removed) {
            for (const auto& root : roots) {
                const auto target = root / pending->levelId;
                if (!validReplayWorldTarget(target, pending->levelId) || !pathExists(target)) continue;
                if (removeReplayWorld(target)) {
                    removed = true;
                    break;
                }
            }
        }
        if (removed) pending = mPendingCleanup.erase(pending);
        else ++pending;
    }

    bool foundWorldRoot = false;
    bool scannedKnownWorldRoot = false;
    for (const auto& root : roots) {
        std::error_code error;
        if (!std::filesystem::is_directory(root, error) || error) continue;
        foundWorldRoot = true;
        if (std::find(mKnownWorldRoots.begin(), mKnownWorldRoots.end(), root.lexically_normal())
            != mKnownWorldRoots.end()) {
            scannedKnownWorldRoot = true;
        }
        if (!mOrphanCleanupPending) continue;
        for (std::filesystem::directory_iterator entry(root, std::filesystem::directory_options::skip_permission_denied, error), end;
             !error && entry != end; entry.increment(error)) {
            const auto name = entry->path().filename().string();
            if (!name.starts_with(ReplayLevelPrefix)) continue;
            const auto pending = std::find_if(mPendingCleanup.begin(), mPendingCleanup.end(), [&](const auto& item) {
                return item.levelId == name && item.graceTicks > 0;
            });
            if (pending == mPendingCleanup.end()) removeReplayWorld(entry->path());
        }
    }

    if (foundWorldRoot && scannedKnownWorldRoot) mOrphanCleanupPending = false;
}

void ReplayWorldLauncher::setClientInstance(bedrocktools::sdk::ClientInstance* client) noexcept {
    mClientInstance.store(client, std::memory_order_release);
}

bedrocktools::sdk::ClientInstance* ReplayWorldLauncher::clientInstance() const noexcept {
    return mClientInstance.load(std::memory_order_acquire);
}

}
