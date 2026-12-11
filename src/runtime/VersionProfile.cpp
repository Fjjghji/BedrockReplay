#include "VersionProfile.hpp"

#include "core/memory/Rtti.hpp"

#include <android/log.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace bedrockreplay::compat {
namespace {

using bedrocktools::memory::SignatureId;

struct SignatureNameEntry {
    SignatureId id;
    std::string_view name;
};

constexpr std::array<SignatureNameEntry, bedrocktools::memory::SignatureCount> kSignatureNames{{
    {SignatureId::VersionString, "VersionString"},
    {SignatureId::NormalTick, "NormalTick"},
    {SignatureId::Time, "Time"},
    {SignatureId::SetTime, "SetTime"},
    {SignatureId::LevelInit, "LevelInit"},
    {SignatureId::LevelDtor, "LevelDtor"},
    {SignatureId::ActorManagerList, "ActorManagerList"},
    {SignatureId::GetFov, "GetFov"},
    {SignatureId::ClientInstanceUpdate, "ClientInstanceUpdate"},
    {SignatureId::ClientInstanceGetMinecraftGame, "ClientInstanceGetMinecraftGame"},
    {SignatureId::RenderLevel, "RenderLevel"},
    {SignatureId::LocalPlayerApplyTurnDelta, "LocalPlayerApplyTurnDelta"},
    {SignatureId::LocalPlayerSwing, "LocalPlayerSwing"},
    {SignatureId::ActorIsPlayer, "ActorIsPlayer"},
    {SignatureId::ActorGetOrCreateUniqueID, "ActorGetOrCreateUniqueID"},
    {SignatureId::ActorGetRuntimeID, "ActorGetRuntimeID"},
    {SignatureId::LoopbackPacketSenderSendToServer, "LoopbackPacketSenderSendToServer"},
    {SignatureId::MinecraftPacketsCreatePacket, "MinecraftPacketsCreatePacket"},
    {SignatureId::RenderChunkCoordinatorSetAllDirty, "RenderChunkCoordinatorSetAllDirty"},
    {SignatureId::ResourcePacksInfoPacketHandle, "ResourcePacksInfoPacketHandle"},
    {SignatureId::ResourcePackStackPacketHandle, "ResourcePackStackPacketHandle"},
    {SignatureId::ItemInHandRendererRenderFirstPerson, "ItemInHandRendererRenderFirstPerson"},
    {SignatureId::NetworkStatisticsPacketSentTo, "NetworkStatisticsPacketSentTo"},
    {SignatureId::NetworkStatisticsPacketReceivedFrom, "NetworkStatisticsPacketReceivedFrom"},
    {SignatureId::MinecraftGameCanStartLocalServer, "MinecraftGameCanStartLocalServer"},
    {SignatureId::MinecraftGameStartLocalServerAsync, "MinecraftGameStartLocalServerAsync"},
    {SignatureId::LevelSettingsDefaultCtor, "LevelSettingsDefaultCtor"},
    {SignatureId::LevelSettingsCopyCtor, "LevelSettingsCopyCtor"},
    {SignatureId::LevelSettingsDtor, "LevelSettingsDtor"},
    {SignatureId::SubChunkSerialize, "SubChunkSerialize"},
    {SignatureId::LevelChunkSerializeBiomes, "LevelChunkSerializeBiomes"},
    {SignatureId::LevelChunkSerializeBorderBlocks, "LevelChunkSerializeBorderBlocks"},
    {SignatureId::LevelChunkSerializeBlockEntities, "LevelChunkSerializeBlockEntities"},
    {SignatureId::LevelChunkSerializeBlockEntitiesForSubChunk, "LevelChunkSerializeBlockEntitiesForSubChunk"},
    {SignatureId::LevelChunkPopulateHeightMapDataForSubChunkPacket, "LevelChunkPopulateHeightMapDataForSubChunkPacket"},
    {SignatureId::ScreenControllerHandleEvent, "ScreenControllerHandleEvent"},
    {SignatureId::LevelRendererPlayerSetupCamera, "LevelRendererPlayerSetupCamera"},
    {SignatureId::FrustumCullerSetFromMatrix, "FrustumCullerSetFromMatrix"},
    {SignatureId::LevelRendererCameraPreRenderUpdate, "LevelRendererCameraPreRenderUpdate"},
    {SignatureId::LevelRendererPlayerUpdateViewArea, "LevelRendererPlayerUpdateViewArea"},
    {SignatureId::ClientInstanceGetRenderCameraComponent, "ClientInstanceGetRenderCameraComponent"},
    {SignatureId::ReplayLevelLoadBlockDefinitions, "ReplayLevelLoadBlockDefinitions"},
    {SignatureId::BlockDefinitionGroupRegisterBlocks, "BlockDefinitionGroupRegisterBlocks"},
    {SignatureId::BlockDefinitionGroupDigestServerBlockProperties, "BlockDefinitionGroupDigestServerBlockProperties"},
    {SignatureId::BlockTypeRegistryFinalizeForRendering, "BlockTypeRegistryFinalizeForRendering"},
    {SignatureId::GeometryGroupLoadModelPackFromStringSync, "GeometryGroupLoadModelPackFromStringSync"},
    {SignatureId::ReplayPacksInfoCollectKeys, "ReplayPacksInfoCollectKeys"},
    {SignatureId::ReplayResourceLocationCtor, "ReplayResourceLocationCtor"},
    {SignatureId::ReplayMinEngineVersionFromString, "ReplayMinEngineVersionFromString"},
    {SignatureId::ReplayInternedStringDtor, "ReplayInternedStringDtor"},
    {SignatureId::ReplayBlockFinalizeComponentStorage, "ReplayBlockFinalizeComponentStorage"},
    {SignatureId::ReplayLegacyBlockMaterialCtor, "ReplayLegacyBlockMaterialCtor"},
    {SignatureId::ReplayBlockCacheComponentData, "ReplayBlockCacheComponentData"},
    {SignatureId::ReplayActorRenderDispatcherRender, "ReplayActorRenderDispatcherRender"},
    {SignatureId::ReplayLoadAllPackResources, "ReplayLoadAllPackResources"},
    {SignatureId::ReplayLoadedResourceDtor, "ReplayLoadedResourceDtor"},
}};

struct JsonVal {
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind{Kind::Null};
    bool boolVal{};
    std::uint64_t uintVal{};
    std::string strVal;
    std::vector<JsonVal> arrayVal;
    std::unordered_map<std::string, JsonVal> objectVal;

    const JsonVal* get(std::string_view key) const {
        if (kind != Kind::Object) return nullptr;
        const auto it = objectVal.find(std::string(key));
        return it == objectVal.end() ? nullptr : &it->second;
    }
};

class MiniJsonParser {
public:
    explicit MiniJsonParser(std::string_view src) : mSrc(src) {}

    bool parse(JsonVal& out) {
        skipWs();
        if (!parseValue(out, 0)) return false;
        skipWs();
        return mPos == mSrc.size();
    }

private:
    void skipWs() {
        while (mPos < mSrc.size()) {
            const char c = mSrc[mPos];
            if (std::isspace(static_cast<unsigned char>(c))) {
                ++mPos;
                continue;
            }
            if (c == '/' && mPos + 1 < mSrc.size() && mSrc[mPos + 1] == '/') {
                mPos += 2;
                while (mPos < mSrc.size() && mSrc[mPos] != '\n') ++mPos;
                continue;
            }
            break;
        }
    }

    bool parseString(std::string& out) {
        if (mPos >= mSrc.size() || mSrc[mPos] != '"') return false;
        ++mPos;
        out.clear();
        while (mPos < mSrc.size()) {
            const char c = mSrc[mPos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (mPos >= mSrc.size()) return false;
                const char esc = mSrc[mPos++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: out.push_back(esc); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parseValue(JsonVal& out, int depth) {
        if (depth > 32) return false;
        skipWs();
        if (mPos >= mSrc.size()) return false;
        const char c = mSrc[mPos];
        if (c == '"') {
            out.kind = JsonVal::Kind::String;
            return parseString(out.strVal);
        }
        if (c == '{') {
            ++mPos;
            out.kind = JsonVal::Kind::Object;
            skipWs();
            if (mPos < mSrc.size() && mSrc[mPos] == '}') {
                ++mPos;
                return true;
            }
            while (mPos < mSrc.size()) {
                skipWs();
                std::string key;
                if (!parseString(key)) return false;
                skipWs();
                if (mPos >= mSrc.size() || mSrc[mPos] != ':') return false;
                ++mPos;
                JsonVal val;
                if (!parseValue(val, depth + 1)) return false;
                out.objectVal.insert_or_assign(std::move(key), std::move(val));
                skipWs();
                if (mPos >= mSrc.size()) return false;
                if (mSrc[mPos] == '}') {
                    ++mPos;
                    return true;
                }
                if (mSrc[mPos] != ',') return false;
                ++mPos;
            }
            return false;
        }
        if (c == '[') {
            ++mPos;
            out.kind = JsonVal::Kind::Array;
            skipWs();
            if (mPos < mSrc.size() && mSrc[mPos] == ']') {
                ++mPos;
                return true;
            }
            while (mPos < mSrc.size()) {
                JsonVal elem;
                if (!parseValue(elem, depth + 1)) return false;
                out.arrayVal.push_back(std::move(elem));
                skipWs();
                if (mPos >= mSrc.size()) return false;
                if (mSrc[mPos] == ']') {
                    ++mPos;
                    return true;
                }
                if (mSrc[mPos] != ',') return false;
                ++mPos;
            }
            return false;
        }
        if (mSrc.substr(mPos, 4) == "true") {
            mPos += 4;
            out.kind = JsonVal::Kind::Bool;
            out.boolVal = true;
            return true;
        }
        if (mSrc.substr(mPos, 5) == "false") {
            mPos += 5;
            out.kind = JsonVal::Kind::Bool;
            out.boolVal = false;
            return true;
        }
        if (mSrc.substr(mPos, 4) == "null") {
            mPos += 4;
            out.kind = JsonVal::Kind::Null;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            const std::size_t start = mPos;
            if (c == '-') ++mPos;
            while (mPos < mSrc.size() && (std::isdigit(static_cast<unsigned char>(mSrc[mPos]))
                    || mSrc[mPos] == '.' || mSrc[mPos] == 'e' || mSrc[mPos] == 'E'
                    || mSrc[mPos] == '+' || mSrc[mPos] == '-')) {
                ++mPos;
            }
            const std::string token(mSrc.substr(start, mPos - start));
            out.kind = JsonVal::Kind::Number;
            out.uintVal = static_cast<std::uint64_t>(std::strtoull(token.c_str(), nullptr, 10));
            return true;
        }
        return false;
    }

    std::string_view mSrc;
    std::size_t mPos{};
};

bool parseUintValue(const JsonVal& val, std::uint64_t& out) {
    if (val.kind == JsonVal::Kind::Number) {
        out = val.uintVal;
        return true;
    }
    if (val.kind == JsonVal::Kind::String && !val.strVal.empty()) {
        char* endPtr = nullptr;
        const int base = (val.strVal.starts_with("0x") || val.strVal.starts_with("0X")) ? 16 : 10;
        const auto parsed = std::strtoull(val.strVal.c_str(), &endPtr, base);
        if (endPtr && *endPtr == '\0') {
            out = static_cast<std::uint64_t>(parsed);
            return true;
        }
    }
    return false;
}

bool versionMatchesPattern(std::string_view version, std::string_view pattern) {
    if (pattern == "*" || pattern == "default") return true;
    if (version.empty() || version == "unknown") return false;
    if (pattern.ends_with(".*")) {
        const auto prefix = pattern.substr(0, pattern.size() - 1);
        return version.starts_with(prefix);
    }
    if (pattern.ends_with('*')) {
        const auto prefix = pattern.substr(0, pattern.size() - 1);
        return version.starts_with(prefix);
    }
    return version == pattern;
}

std::string sanitizeVersionString(std::string_view raw) {
    std::string cleaned;
    bool started = false;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == 0xC2 && i + 2 < raw.size() && static_cast<unsigned char>(raw[i + 1]) == 0xA7) {
            i += 2;
            continue;
        }
        if (std::isdigit(c)) {
            started = true;
            cleaned.push_back(static_cast<char>(c));
        } else if (started && c == '.') {
            cleaned.push_back('.');
        } else if (started) {
            break;
        }
    }
    while (!cleaned.empty() && cleaned.back() == '.') cleaned.pop_back();
    return cleaned.empty() ? "unknown" : cleaned;
}

} // namespace

VersionProfile& VersionProfile::get() {
    static VersionProfile instance;
    return instance;
}

std::string_view VersionProfile::signatureName(SignatureId id) {
    const auto idx = static_cast<std::size_t>(id);
    if (idx < kSignatureNames.size() && kSignatureNames[idx].id == id) {
        return kSignatureNames[idx].name;
    }
    return "Unknown";
}

bool VersionProfile::signatureIdByName(std::string_view name, SignatureId& out) {
    for (const auto& entry : kSignatureNames) {
        if (entry.name == name) {
            out = entry.id;
            return true;
        }
    }
    return false;
}

void VersionProfile::initialize(const std::filesystem::path& resourceDir, const std::filesystem::path& configDir) {
    std::scoped_lock lock(mMutex);
    if (mInitialized && mResourceDir == resourceDir && mConfigDir == configDir) return;
    mResourceDir = resourceDir;
    mConfigDir = configDir;
    if (mDetectedVersion == "unknown") {
        mDetectedVersion = sanitizeVersionString(bedrocktools::core::rtti::detectMinecraftVersion());
    }
    std::error_code ec;
    if (!mConfigDir.empty()) {
        std::filesystem::create_directories(mConfigDir / "versions", ec);
    }
    mInitialized = true;
    reloadProfilesLocked();
}

void VersionProfile::setDetectedVersion(std::string version) {
    const auto cleaned = sanitizeVersionString(version);
    if (cleaned == "unknown") return;
    std::scoped_lock lock(mMutex);
    if (cleaned == mDetectedVersion) return;
    mDetectedVersion = cleaned;
    if (mInitialized) reloadProfilesLocked();
}

std::string VersionProfile::detectedVersion() const {
    std::scoped_lock lock(mMutex);
    return mDetectedVersion;
}

std::string VersionProfile::activeProfileName() const {
    std::scoped_lock lock(mMutex);
    return mActiveProfile;
}

RuntimeOffsets VersionProfile::offsets() const {
    std::scoped_lock lock(mMutex);
    return mOffsets;
}

std::vector<std::string> VersionProfile::signatureOverrides(SignatureId id) const {
    std::scoped_lock lock(mMutex);
    const auto it = mSignatureOverrides.find(static_cast<std::size_t>(id));
    return it == mSignatureOverrides.end() ? std::vector<std::string>{} : it->second;
}

void VersionProfile::applyProfileObjectLocked(const void* nodePtr, std::string_view label) {
    const auto* node = static_cast<const JsonVal*>(nodePtr);
    if (!node || node->kind != JsonVal::Kind::Object) return;
    if (!label.empty()) mActiveProfile = std::string(label);

    if (const auto* sigs = node->get("signatures"); sigs && sigs->kind == JsonVal::Kind::Object) {
        for (const auto& [name, val] : sigs->objectVal) {
            SignatureId id{};
            if (!signatureIdByName(name, id)) continue;
            std::vector<std::string> patterns;
            if (val.kind == JsonVal::Kind::String && !val.strVal.empty()) {
                patterns.push_back(val.strVal);
            } else if (val.kind == JsonVal::Kind::Array) {
                for (const auto& elem : val.arrayVal) {
                    if (elem.kind == JsonVal::Kind::String && !elem.strVal.empty()) {
                        patterns.push_back(elem.strVal);
                    }
                }
            }
            if (!patterns.empty()) {
                mSignatureOverrides[static_cast<std::size_t>(id)] = std::move(patterns);
            }
        }
    }

    if (const auto* offs = node->get("offsets"); offs && offs->kind == JsonVal::Kind::Object) {
        const auto readSize = [&](std::string_view key, std::size_t& target) {
            if (const auto* v = offs->get(key)) {
                std::uint64_t parsed{};
                if (parseUintValue(*v, parsed)) target = static_cast<std::size_t>(parsed);
            }
        };
        const auto readPtr = [&](std::string_view key, std::uintptr_t& target) {
            if (const auto* v = offs->get(key)) {
                std::uint64_t parsed{};
                if (parseUintValue(*v, parsed)) target = static_cast<std::uintptr_t>(parsed);
            }
        };
        readSize("BlockSource_fireBlockChanged", mOffsets.blockSourceFireBlockChangedSlot);
        readSize("BlockSource_getDimensionId", mOffsets.blockSourceGetDimensionIdSlot);
        readSize("BlockSource_clip", mOffsets.blockSourceClipSlot);
        readSize("ScreenController_handleEvent", mOffsets.screenControllerHandleEventSlot);
        readSize("ClientInstance_getMinecraftGame", mOffsets.clientInstanceGetMinecraftGameSlot);
        readSize("TouchControl_draw", mOffsets.touchControlDrawSlot);
        readSize("Actor_heldItemSlot", mOffsets.actorHeldItemSlot);
        readSize("LevelRendererPlayer_updateCameraFromSetupCamera", mOffsets.levelRendererUpdateCameraFromSetupCamera);
        readSize("LevelSettings_gameType", mOffsets.levelSettingsGameType);
        readSize("LevelSettings_forceGameType", mOffsets.levelSettingsForceGameType);
        readSize("LevelSettings_generatorType", mOffsets.levelSettingsGeneratorType);
        readSize("LevelSettings_achievementsDisabled", mOffsets.levelSettingsAchievementsDisabled);
        readSize("LevelSettings_time", mOffsets.levelSettingsTime);
        readSize("LevelSettings_cheatsEnabled", mOffsets.levelSettingsCheatsEnabled);
        readSize("LevelSettings_commandsEnabled", mOffsets.levelSettingsCommandsEnabled);
        readSize("LevelSettings_defaultSpawn", mOffsets.levelSettingsDefaultSpawn);
        readPtr("MobEquipment_getIdRva", mOffsets.mobEquipmentGetIdRva);
        readPtr("MobEquipment_writeRva", mOffsets.mobEquipmentWriteRva);
        readPtr("MobEquipment_payloadFromItemRva", mOffsets.mobEquipmentPayloadFromItemRva);
        readPtr("Actor_offhandItemRva", mOffsets.actorOffhandItemRva);
        readPtr("MobArmor_getIdRva", mOffsets.mobArmorGetIdRva);
        readPtr("MobArmor_writeRva", mOffsets.mobArmorWriteRva);
        readPtr("MobArmor_payloadDtorRva", mOffsets.mobArmorPayloadDtorRva);
        readPtr("MobArmor_payloadFromActorRva", mOffsets.mobArmorPayloadFromActorRva);
        if (const auto* v = offs->get("verifyEquipmentVtableRva"); v && v->kind == JsonVal::Kind::Bool) {
            mOffsets.verifyEquipmentVtableRva = v->boolVal;
        }
    }
}

bool VersionProfile::applyJsonFileLocked(const std::filesystem::path& path, const std::string& versionFilter) {
    std::error_code ec;
    if (path.empty() || !std::filesystem::is_regular_file(path, ec)) return false;
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    std::ostringstream buffer;
    buffer << input.rdbuf();
    const std::string content = buffer.str();
    if (content.empty()) return false;

    JsonVal root;
    MiniJsonParser parser(content);
    if (!parser.parse(root) || root.kind != JsonVal::Kind::Object) return false;

    bool applied = false;
    if (const auto* profiles = root.get("profiles"); profiles && profiles->kind == JsonVal::Kind::Object) {
        // Apply wildcard/default first, then more specific version prefixes, then exact match
        std::vector<std::pair<std::string, const JsonVal*>> matched;
        for (const auto& [pattern, node] : profiles->objectVal) {
            if (versionMatchesPattern(versionFilter, pattern)) {
                matched.emplace_back(pattern, &node);
            }
        }
        std::sort(matched.begin(), matched.end(), [](const auto& a, const auto& b) {
            const auto rank = [](const std::string& s) -> std::size_t {
                if (s == "*" || s == "default") return 0;
                if (s.ends_with('*')) return s.size();
                return 1000 + s.size();
            };
            return rank(a.first) < rank(b.first);
        });
        for (const auto& [pattern, node] : matched) {
            applyProfileObjectLocked(node, path.filename().string() + ":" + pattern);
            applied = true;
        }
    } else if (root.get("signatures") || root.get("offsets")) {
        applyProfileObjectLocked(&root, path.filename().string());
        applied = true;
    }
    return applied;
}

void VersionProfile::reloadProfilesLocked() {
    mOffsets = RuntimeOffsets{};
    mSignatureOverrides.clear();
    mActiveProfile = "builtin-auto";

    if (!mResourceDir.empty()) {
        applyJsonFileLocked(mResourceDir / "versions" / "profiles.json", mDetectedVersion);
    }
    if (!mConfigDir.empty()) {
        const auto versionsDir = mConfigDir / "versions";
        applyJsonFileLocked(versionsDir / "profiles.json", mDetectedVersion);
        if (mDetectedVersion != "unknown") {
            applyJsonFileLocked(versionsDir / (mDetectedVersion + ".json"), mDetectedVersion);
        }
        applyJsonFileLocked(versionsDir / "override.json", mDetectedVersion);
    }
}

void VersionProfile::writeDiagnostics(
    std::size_t resolvedCount,
    std::size_t totalCount,
    const std::vector<SignatureId>& missingRequired,
    const std::vector<SignatureId>& missingOptional
) const {
    std::filesystem::path logPath;
    std::string version;
    std::string profile;
    {
        std::scoped_lock lock(mMutex);
        if (!mConfigDir.empty()) logPath = mConfigDir / "bedrockreplay.log";
        version = mDetectedVersion;
        profile = mActiveProfile;
    }

    __android_log_print(
        ANDROID_LOG_INFO,
        "BedrockReplay",
        "MC=%s profile=%s signatures=%zu/%zu missing_req=%zu missing_opt=%zu",
        version.c_str(),
        profile.c_str(),
        resolvedCount,
        totalCount,
        missingRequired.size(),
        missingOptional.size()
    );

    if (logPath.empty()) return;
    std::ofstream out(logPath, std::ios::trunc);
    if (!out) return;
    out << "=== BedrockReplay Diagnostics ===\n";
    out << "Minecraft version : " << version << "\n";
    out << "Active profile    : " << profile << "\n";
    out << "Signatures found  : " << resolvedCount << " / " << totalCount << "\n";
    if (!missingRequired.empty()) {
        out << "Missing REQUIRED signatures (" << missingRequired.size() << "):\n";
        for (const auto id : missingRequired) {
            out << "  - " << signatureName(id) << "\n";
        }
    }
    if (!missingOptional.empty()) {
        out << "Missing OPTIONAL signatures (" << missingOptional.size() << "):\n";
        for (const auto id : missingOptional) {
            out << "  - " << signatureName(id) << "\n";
        }
    }
}

void VersionProfile::appendDiagnosticLine(std::string_view line) const {
    __android_log_print(ANDROID_LOG_INFO, "BedrockReplay", "%.*s", static_cast<int>(line.size()), line.data());
    std::filesystem::path logPath;
    {
        std::scoped_lock lock(mMutex);
        if (!mConfigDir.empty()) logPath = mConfigDir / "bedrockreplay.log";
    }
    if (logPath.empty()) return;
    std::ofstream out(logPath, std::ios::app);
    if (out) out << line << '\n';
}

} // namespace bedrockreplay::compat
