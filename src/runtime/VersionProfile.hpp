#pragma once

#include <bedrocktools/memory/Signatures.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bedrockreplay::compat {

struct RuntimeOffsets {
    // VTable slots
    std::size_t blockSourceFireBlockChangedSlot{64};
    std::size_t blockSourceGetDimensionIdSlot{18};
    std::size_t blockSourceClipSlot{51};
    std::size_t screenControllerHandleEventSlot{4};
    std::size_t clientInstanceGetMinecraftGameSlot{79};
    std::size_t touchControlDrawSlot{5};
    std::size_t actorHeldItemSlot{78};

    // LevelRendererPlayer relative offset
    std::size_t levelRendererUpdateCameraFromSetupCamera{0x694};

    // LevelSettings offsets
    std::size_t levelSettingsGameType{0x8};
    std::size_t levelSettingsForceGameType{0x14};
    std::size_t levelSettingsGeneratorType{0x18};
    std::size_t levelSettingsAchievementsDisabled{0x68};
    std::size_t levelSettingsTime{0x74};
    std::size_t levelSettingsCheatsEnabled{0x96};
    std::size_t levelSettingsCommandsEnabled{0x98};
    std::size_t levelSettingsDefaultSpawn{0xD0};

    // Optional equipment snapshot RVAs (0 = disabled unless version-verified)
    std::uintptr_t mobEquipmentGetIdRva{0xdc02558};
    std::uintptr_t mobEquipmentWriteRva{0xdc02d0c};
    std::uintptr_t mobEquipmentPayloadFromItemRva{0xdc06064};
    std::uintptr_t actorOffhandItemRva{0xfd9ccac};
    std::uintptr_t mobArmorGetIdRva{0xdbf78bc};
    std::uintptr_t mobArmorWriteRva{0xdbf7f64};
    std::uintptr_t mobArmorPayloadDtorRva{0xdbf7500};
    std::uintptr_t mobArmorPayloadFromActorRva{0xdbfa704};
    bool verifyEquipmentVtableRva{true};
};

class VersionProfile {
public:
    static VersionProfile& get();

    void initialize(const std::filesystem::path& resourceDir, const std::filesystem::path& configDir);
    void setDetectedVersion(std::string version);

    std::string detectedVersion() const;
    std::string activeProfileName() const;
    RuntimeOffsets offsets() const;

    std::vector<std::string> signatureOverrides(bedrocktools::memory::SignatureId id) const;

    void writeDiagnostics(
        std::size_t resolvedCount,
        std::size_t totalCount,
        const std::vector<bedrocktools::memory::SignatureId>& missingRequired,
        const std::vector<bedrocktools::memory::SignatureId>& missingOptional
    ) const;

    void appendDiagnosticLine(std::string_view line) const;

    static std::string_view signatureName(bedrocktools::memory::SignatureId id);
    static bool signatureIdByName(std::string_view name, bedrocktools::memory::SignatureId& out);

private:
    VersionProfile() = default;

    void reloadProfilesLocked();
    bool applyJsonFileLocked(const std::filesystem::path& path, const std::string& versionFilter);
    void applyProfileObjectLocked(const void* nodePtr, std::string_view label);

    mutable std::mutex mMutex;
    std::filesystem::path mResourceDir;
    std::filesystem::path mConfigDir;
    std::string mDetectedVersion{"unknown"};
    std::string mActiveProfile{"builtin-default"};
    RuntimeOffsets mOffsets{};
    std::unordered_map<std::size_t, std::vector<std::string>> mSignatureOverrides;
    bool mInitialized{};
};

} // namespace bedrockreplay::compat
