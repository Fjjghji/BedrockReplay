#include "ReplayWorldSettings.hpp"

#include "runtime/VersionProfile.hpp"
#include <bedrocktools/memory/Signatures.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace bedrocktools::replay {
namespace {

constexpr int SpectatorGameType = 6;
constexpr int VoidGeneratorType = 5;
constexpr std::string_view ReplayLevelPrefix = "__playback_replay_world__";

}

ReplayWorldSettings& ReplayWorldSettings::get() {
    static ReplayWorldSettings settings;
    return settings;
}

ReplayWorldSettings::~ReplayWorldSettings() {
    std::scoped_lock lock(mMutex);
    destroyLocked();
}

void ReplayWorldSettings::configureReplayWorldLocked() {
    const auto offsets = bedrockreplay::compat::VersionProfile::get().offsets();
    const auto readI32 = [this](std::size_t offset) -> std::int32_t {
        std::int32_t v{};
        if (offset + sizeof(v) <= mStorage.size()) std::memcpy(&v, mStorage.data() + offset, sizeof(v));
        return v;
    };
    const auto writeField = [this](std::size_t offset, const auto& value) {
        if (offset + sizeof(value) <= mStorage.size()) {
            std::memcpy(mStorage.data() + offset, &value, sizeof(value));
        }
    };
    // Verify 32-bit default values look like normal enum/int fields before patching
    const auto origGameType = readI32(offsets.levelSettingsGameType);
    const auto origGenerator = readI32(offsets.levelSettingsGeneratorType);
    bedrockreplay::compat::VersionProfile::get().appendDiagnosticLine(
        "[Settings] origGT=" + std::to_string(origGameType) + " origGen=" + std::to_string(origGenerator));
    if (origGameType >= -1 && origGameType <= 8) {
        writeField(offsets.levelSettingsGameType, SpectatorGameType);
        writeField(offsets.levelSettingsForceGameType, true);
    }
    if (origGenerator >= -1 && origGenerator <= 8) {
        writeField(offsets.levelSettingsGeneratorType, VoidGeneratorType);
    }
    writeField(offsets.levelSettingsAchievementsDisabled, true);
    writeField(offsets.levelSettingsTime, mInitialTime);
    writeField(offsets.levelSettingsCheatsEnabled, true);
    writeField(offsets.levelSettingsCommandsEnabled, true);
    if (mHasDefaultSpawn && offsets.levelSettingsDefaultSpawn + sizeof(mDefaultSpawn) <= mStorage.size()) {
        std::memcpy(mStorage.data() + offsets.levelSettingsDefaultSpawn, mDefaultSpawn.data(), sizeof(mDefaultSpawn));
    }
}

bool ReplayWorldSettings::destroyLocked() {
    if (!mConstructed) return true;
    const auto address = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::LevelSettingsDtor);
    if (!address) return false;
    using Fn = void(*)(void*);
    reinterpret_cast<Fn>(address)(mStorage.data());
    mStorage.fill(std::byte{});
    mConstructed = false;
    return true;
}

bool ReplayWorldSettings::capture(const void* levelSettings, std::string_view levelId) {
    if (!levelSettings || levelId.starts_with(ReplayLevelPrefix)) return false;
    std::scoped_lock lock(mMutex);
    if (mConstructed && !destroyLocked()) return false;
    const auto address = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::LevelSettingsCopyCtor);
    if (!address) return false;
    using Fn = void*(*)(void*, const void*);
    reinterpret_cast<Fn>(address)(mStorage.data(), levelSettings);
    configureReplayWorldLocked();
    mConstructed = true;
    return true;
}

bool ReplayWorldSettings::ensureAvailable() {
    std::scoped_lock lock(mMutex);
    if (mConstructed) return true;
    const auto address = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::LevelSettingsDefaultCtor);
    if (!address) return false;
    using Fn = void*(*)(void*);
    reinterpret_cast<Fn>(address)(mStorage.data());
    configureReplayWorldLocked();
    mConstructed = true;
    return true;
}

bool ReplayWorldSettings::setDefaultSpawn(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    constexpr auto minimum = static_cast<double>(std::numeric_limits<int>::min());
    constexpr auto maximum = static_cast<double>(std::numeric_limits<int>::max());
    const double flooredX = std::floor(static_cast<double>(x));
    const double flooredY = std::floor(static_cast<double>(y));
    const double flooredZ = std::floor(static_cast<double>(z));
    if (flooredX < minimum || flooredX > maximum
        || flooredY < minimum || flooredY > maximum
        || flooredZ < minimum || flooredZ > maximum) {
        return false;
    }

    std::scoped_lock lock(mMutex);
    mDefaultSpawn = {
        static_cast<int>(flooredX),
        static_cast<int>(flooredY),
        static_cast<int>(flooredZ)
    };
    mHasDefaultSpawn = true;
    if (mConstructed) configureReplayWorldLocked();
    return true;
}

void ReplayWorldSettings::setInitialTime(int time) {
    std::scoped_lock lock(mMutex);
    mInitialTime = time;
    if (mConstructed) configureReplayWorldLocked();
}

bool ReplayWorldSettings::prepareFresh() {
    std::scoped_lock lock(mMutex);
    if (mConstructed && !destroyLocked()) return false;
    const auto address = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::LevelSettingsDefaultCtor);
    if (!address) return false;
    using Fn = void*(*)(void*);
    reinterpret_cast<Fn>(address)(mStorage.data());
    configureReplayWorldLocked();
    mConstructed = true;
    return true;
}

bool ReplayWorldSettings::available() const {
    std::scoped_lock lock(mMutex);
    return mConstructed;
}

const void* ReplayWorldSettings::data() const {
    std::scoped_lock lock(mMutex);
    return mConstructed ? mStorage.data() : nullptr;
}

void ReplayWorldSettings::clear() {
    std::scoped_lock lock(mMutex);
    destroyLocked();
}

}
