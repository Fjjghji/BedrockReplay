#pragma once

#include <bedrocktools/sdk/Types.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace bedrocktools::replay {

std::filesystem::path voiceReplayPath(const std::filesystem::path& replayPath);

class ReplayVoice {
public:
    static constexpr std::uint32_t SampleRate = 48000;
    static constexpr std::uint16_t DefaultBridgePort = 24455;

    struct SpeakerSummary {
        std::uint16_t id{};
        std::string name;
        bool spatial3D{true};
        float rangeBlocks{48.0f};
        std::size_t chunkCount{};
        double durationSeconds{};
    };

    struct BridgeStatus {
        bool running{};
        std::uint16_t port{DefaultBridgePort};
        std::uint64_t packetsReceived{};
        std::uint64_t chunksRecorded{};
        std::string lastSpeaker;
        bool recentlyActive{};
    };

    struct ListenerPose {
        bedrocktools::sdk::Vec3 position{};
        bedrocktools::sdk::Vec3 forward{0.0f, 0.0f, 1.0f};
        bedrocktools::sdk::Vec3 right{-1.0f, 0.0f, 0.0f};
        bool valid{};
    };

    struct SpeakerSpatialState {
        std::string normalizedName;
        bedrocktools::sdk::Vec3 position{};
        float occlusion{};
        bool isRecordingPlayer{};
        bool available{};
    };

    static ReplayVoice& get();
    ~ReplayVoice();

    // Lifecycle & local VoiceCraft UDP bridge
    void startNetworkBridge(const std::filesystem::path& configDir);
    void shutdown();

    // Recording hooks (called by ReplayRecorder)
    void beginRecording(const std::filesystem::path& finalReplayPath);
    void setRecordingPaused(bool paused);
    void onRecordTick(std::uint64_t tick);
    void finishRecording(bool commit);
    bool isRecording() const noexcept;

    // Playback hooks (called by ReplayPlayer / ReplayRuntime)
    bool openPlayback(const std::filesystem::path& replayPath);
    void closePlayback();
    void updatePlaybackScene(
        double renderTick,
        bool playing,
        bool muted,
        bool exporting,
        float playbackSpeed,
        const ListenerPose& listener,
        std::vector<SpeakerSpatialState> speakers
    );

    // Offline 3D audio rendering for MP4 AAC export (called by ReplayExporter)
    bool hasVoiceData() const;
    void beginExportMix();
    void renderExportStereoSlice(
        double fromTick,
        double toTick,
        std::size_t frameCount,
        std::vector<std::int16_t>& outInterleavedPcm16
    );
    void endExportMix();

    // Attach external .wav voice track to a replay
    bool importWavTrack(
        const std::filesystem::path& replayPath,
        const std::filesystem::path& wavPath,
        std::string speakerName,
        std::uint32_t startTick,
        bool spatial3D,
        std::string* error = nullptr
    );

    // Settings & diagnostics
    void setMasterVolume(float volume);
    float masterVolume() const noexcept;
    void setProximityRange(float blocks);
    float proximityRange() const noexcept;
    void setWallAcoustics(bool enabled);
    bool wallAcoustics() const noexcept;
    void saveSettings();

    std::vector<SpeakerSummary> loadedSpeakers() const;
    std::size_t loadedChunkCount() const;
    BridgeStatus bridgeStatus() const;

    static ListenerPose listenerPoseFromAngles(
        const bedrocktools::sdk::Vec3& position,
        float yawDegrees,
        float pitchDegrees,
        float rollDegrees = 0.0f
    );
    static std::string normalizePlayerName(std::string_view name);

private:
    struct SpeakerRecord {
        std::uint16_t id{};
        std::string name;
        std::string normalizedName;
        bool spatial3D{true};
        float defaultRange{48.0f};
    };

    struct VoiceChunk {
        std::uint32_t startTick{};
        std::uint16_t subTickMs{};
        std::uint16_t speakerId{};
        std::uint16_t flags{};
        std::uint16_t fxId{};
        std::uint32_t sampleCount{};
        std::vector<std::uint8_t> payload;

        double startTickExact() const noexcept {
            return static_cast<double>(startTick) + static_cast<double>(subTickMs) * 0.02;
        }
        double endTickExact() const noexcept {
            return startTickExact() + static_cast<double>(sampleCount) * (20.0 / static_cast<double>(SampleRate));
        }
    };

    struct SceneSnapshot {
        double renderTick{};
        float playbackSpeed{1.0f};
        bool playing{};
        bool muted{};
        bool exporting{};
        ListenerPose listener;
        std::vector<SpeakerSpatialState> speakers;
    };

    struct MixerChannelState {
        float lowPassState{};
        float smoothedGain{};
        float smoothedPan{};
        bool initialized{};
    };

    struct MixerState {
        std::unordered_map<std::uint16_t, MixerChannelState> channels;
        std::vector<float> reverbDelayL;
        std::vector<float> reverbDelayR;
        std::size_t reverbCursor{};
        double cursorTick{};
        bool cursorValid{};

        void reset();
    };

    struct AudioOutputImpl;

    ReplayVoice();

    void loadSettingsLocked();
    void networkLoop();
    void handleUdpDatagram(const std::uint8_t* data, std::size_t size, const void* peerAddr, std::size_t peerLen);
    void ingestSpeakerPcmLocked(
        std::string_view rawName,
        const float* monoSamples,
        std::size_t sampleCount,
        std::uint32_t inputSampleRate,
        bool spatial3D,
        std::uint16_t fxId,
        float rangeBlocks
    );
    std::uint16_t findOrAddRecordingSpeakerLocked(std::string_view rawName, bool spatial3D, float rangeBlocks);

    static bool writeVoiceFile(
        const std::filesystem::path& path,
        const std::vector<SpeakerRecord>& speakers,
        const std::vector<VoiceChunk>& chunks
    );
    static bool readVoiceFile(
        const std::filesystem::path& path,
        std::vector<SpeakerRecord>& speakers,
        std::vector<VoiceChunk>& chunks
    );

    void mixStereoBlockLocked(
        double startTick,
        double ticksPerSample,
        float* outInterleavedLR,
        std::size_t frameCount,
        const SceneSnapshot& scene,
        MixerState& state
    ) const;

    void startAudioOutputLocked();
    void stopAudioOutputLocked();
    void audioDataCallback(float* output, std::size_t frameCount);

    // Config & bridge
    mutable std::mutex mConfigMutex;
    std::filesystem::path mConfigDir;
    std::string mBindAddress{"127.0.0.1"};
    std::uint16_t mBridgePort{DefaultBridgePort};
    std::atomic<float> mMasterVolume{1.0f};
    std::atomic<float> mProximityRange{48.0f};
    std::atomic_bool mWallAcoustics{true};

    std::atomic_bool mBridgeRunning{false};
    int mUdpSocket{-1};
    std::thread mBridgeThread;
    std::atomic<std::uint64_t> mPacketsReceived{0};
    std::atomic<std::uint64_t> mChunksRecorded{0};
    std::atomic<std::uint64_t> mLastPacketTimeMs{0};
    mutable std::mutex mBridgeInfoMutex;
    std::string mLastSpeakerName;

    // Recording state
    mutable std::mutex mRecordMutex;
    std::atomic_bool mRecordingActive{false};
    std::atomic_bool mRecordingPaused{false};
    std::filesystem::path mRecordFinalPath;
    std::filesystem::path mRecordTempPath;
    std::uint64_t mRecordTick{};
    std::chrono::steady_clock::time_point mRecordTickAt{};
    std::vector<SpeakerRecord> mRecordSpeakers;
    std::unordered_map<std::string, std::uint16_t> mRecordSpeakerIndex;
    std::vector<VoiceChunk> mRecordChunks;

    // Playback data (immutable while loaded except on WAV import reload)
    mutable std::mutex mPlaybackDataMutex;
    std::filesystem::path mPlaybackReplayPath;
    std::vector<SpeakerRecord> mPlaySpeakers;
    std::vector<VoiceChunk> mPlayChunks;

    // Live audio scene snapshot & mixer state
    mutable std::mutex mSceneMutex;
    SceneSnapshot mScene;
    MixerState mLiveMixer;
    MixerState mExportMixer;
    std::unique_ptr<AudioOutputImpl> mAudioOutput;
};

} // namespace bedrocktools::replay
