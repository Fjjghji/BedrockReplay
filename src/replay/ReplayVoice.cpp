#include "ReplayVoice.hpp"

#include "runtime/VersionProfile.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <limits>
#include <sstream>
#include <system_error>

#if defined(__ANDROID__) || defined(__linux__)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace bedrocktools::replay {
namespace {

constexpr std::array<char, 8> VoiceFileMagic{'B', 'R', 'V', 'O', 'I', 'C', 'E', '1'};
constexpr std::uint32_t VoiceFileVersion = 1;
constexpr std::uint32_t MaxSpeakers = 1024;
constexpr std::uint32_t MaxChunks = 2'000'000;
constexpr std::size_t ChunkFrameSize = 960; // 20ms @ 48kHz
constexpr float Pi = 3.14159265358979323846f;
constexpr float DegToRad = Pi / 180.0f;

constexpr std::uint16_t ChunkFlagSpatial3D = 1u << 0;
constexpr std::uint16_t ChunkFlagAmbient2D = 1u << 1;
constexpr std::uint16_t ChunkFlagImaAdpcm  = 1u << 2;
constexpr std::uint16_t ChunkFlagHasFx     = 1u << 3;

constexpr std::uint8_t UdpFlagSpatial3D = 1u << 0;
constexpr std::uint8_t UdpFlagAmbient2D = 1u << 1;
constexpr std::uint8_t UdpFlagFloat32   = 1u << 2;
constexpr std::uint8_t UdpFlagHasFx     = 1u << 3;

// Standard IMA-ADPCM lookup tables
constexpr std::array<int, 16> ImaIndexTable = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

constexpr std::array<int, 89> ImaStepTable = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

std::vector<std::uint8_t> encodeImaAdpcm(const std::int16_t* samples, std::size_t count) {
    if (!samples || count == 0) return {};
    const std::size_t nibbleBytes = count > 1 ? (count) / 2 : 0; // samples[1..count-1] packed 2 per byte
    std::vector<std::uint8_t> out(4 + nibbleBytes, 0);
    int predictor = samples[0];
    int stepIndex = 0;
    out[0] = static_cast<std::uint8_t>(predictor & 0xFF);
    out[1] = static_cast<std::uint8_t>((predictor >> 8) & 0xFF);
    out[2] = static_cast<std::uint8_t>(stepIndex);
    out[3] = 0;

    for (std::size_t i = 1; i < count; ++i) {
        int step = ImaStepTable[static_cast<std::size_t>(stepIndex)];
        int diff = static_cast<int>(samples[i]) - predictor;
        int code = 0;
        if (diff < 0) {
            code = 8;
            diff = -diff;
        }
        int delta = step >> 3;
        if (diff >= step) {
            code |= 4;
            diff -= step;
            delta += step;
        }
        if (diff >= (step >> 1)) {
            code |= 2;
            diff -= (step >> 1);
            delta += (step >> 1);
        }
        if (diff >= (step >> 2)) {
            code |= 1;
            delta += (step >> 2);
        }
        predictor += (code & 8) ? -delta : delta;
        predictor = std::clamp(predictor, -32768, 32767);
        stepIndex = std::clamp(stepIndex + ImaIndexTable[static_cast<std::size_t>(code & 0xF)], 0, 88);

        const std::size_t idx = i - 1;
        const std::size_t bytePos = 4 + (idx >> 1);
        if ((idx & 1u) == 0) out[bytePos] = static_cast<std::uint8_t>(code & 0xF);
        else out[bytePos] |= static_cast<std::uint8_t>((code & 0xF) << 4);
    }
    return out;
}

std::size_t decodeImaAdpcm(const std::uint8_t* data, std::size_t size, std::int16_t* out, std::size_t maxSamples) {
    if (!data || size < 4 || !out || maxSamples == 0) return 0;
    int predictor = static_cast<std::int16_t>(
        static_cast<std::uint16_t>(data[0]) | (static_cast<std::uint16_t>(data[1]) << 8)
    );
    int stepIndex = std::clamp(static_cast<int>(data[2]), 0, 88);
    out[0] = static_cast<std::int16_t>(predictor);
    std::size_t written = 1;

    const std::size_t nibbleCount = (size - 4) * 2;
    for (std::size_t i = 0; i < nibbleCount && written < maxSamples; ++i) {
        const std::uint8_t byte = data[4 + (i >> 1)];
        const int code = (i & 1u) == 0 ? (byte & 0xF) : ((byte >> 4) & 0xF);
        const int step = ImaStepTable[static_cast<std::size_t>(stepIndex)];
        int delta = step >> 3;
        if (code & 4) delta += step;
        if (code & 2) delta += (step >> 1);
        if (code & 1) delta += (step >> 2);
        predictor += (code & 8) ? -delta : delta;
        predictor = std::clamp(predictor, -32768, 32767);
        stepIndex = std::clamp(stepIndex + ImaIndexTable[static_cast<std::size_t>(code)], 0, 88);
        out[written++] = static_cast<std::int16_t>(predictor);
    }
    return written;
}

std::uint16_t readU16LE(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0]) | (static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t readU32LE(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0])
        | (static_cast<std::uint32_t>(p[1]) << 8)
        | (static_cast<std::uint32_t>(p[2]) << 16)
        | (static_cast<std::uint32_t>(p[3]) << 24);
}

template <class T>
bool readPod(std::istream& in, T& value) {
    in.read(reinterpret_cast<char*>(&value), sizeof(T));
    return static_cast<bool>(in);
}

template <class T>
bool writePod(std::ostream& out, const T& value) {
    out.write(reinterpret_cast<const char*>(&value), sizeof(T));
    return static_cast<bool>(out);
}

std::uint64_t monotonicNowMs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

// Dynamic AAudio bindings (no compile-time libaaudio.so linkage required)
struct AAudioStream;
struct AAudioStreamBuilder;
using AAudioDataCallback = std::int32_t (*)(AAudioStream*, void* userData, void* audioData, std::int32_t numFrames);

struct AAudioApi {
    using CreateBuilderFn = std::int32_t (*)(AAudioStreamBuilder**);
    using DeleteBuilderFn = std::int32_t (*)(AAudioStreamBuilder*);
    using SetIntFn = void (*)(AAudioStreamBuilder*, std::int32_t);
    using SetCallbackFn = void (*)(AAudioStreamBuilder*, AAudioDataCallback, void*);
    using OpenStreamFn = std::int32_t (*)(AAudioStreamBuilder*, AAudioStream**);
    using StreamOpFn = std::int32_t (*)(AAudioStream*);
    using GetIntFn = std::int32_t (*)(AAudioStream*);

    CreateBuilderFn createBuilder{};
    DeleteBuilderFn deleteBuilder{};
    SetIntFn setDirection{};
    SetIntFn setSharingMode{};
    SetIntFn setSampleRate{};
    SetIntFn setChannelCount{};
    SetIntFn setFormat{};
    SetIntFn setPerformanceMode{};
    SetCallbackFn setDataCallback{};
    OpenStreamFn openStream{};
    StreamOpFn requestStart{};
    StreamOpFn requestStop{};
    StreamOpFn closeStream{};
    GetIntFn getSampleRate{};

    bool ready() const noexcept {
        return createBuilder && deleteBuilder && setDirection && setSampleRate
            && setChannelCount && setFormat && setDataCallback && openStream
            && requestStart && requestStop && closeStream;
    }
};

const AAudioApi& loadAAudioApi() {
    static const AAudioApi api = [] {
        AAudioApi result;
#if defined(__ANDROID__)
        void* lib = dlopen("libaaudio.so", RTLD_NOW | RTLD_LOCAL);
        if (!lib) return result;
        result.createBuilder = reinterpret_cast<AAudioApi::CreateBuilderFn>(dlsym(lib, "AAudio_createStreamBuilder"));
        result.deleteBuilder = reinterpret_cast<AAudioApi::DeleteBuilderFn>(dlsym(lib, "AAudioStreamBuilder_delete"));
        result.setDirection = reinterpret_cast<AAudioApi::SetIntFn>(dlsym(lib, "AAudioStreamBuilder_setDirection"));
        result.setSharingMode = reinterpret_cast<AAudioApi::SetIntFn>(dlsym(lib, "AAudioStreamBuilder_setSharingMode"));
        result.setSampleRate = reinterpret_cast<AAudioApi::SetIntFn>(dlsym(lib, "AAudioStreamBuilder_setSampleRate"));
        result.setChannelCount = reinterpret_cast<AAudioApi::SetIntFn>(dlsym(lib, "AAudioStreamBuilder_setChannelCount"));
        result.setFormat = reinterpret_cast<AAudioApi::SetIntFn>(dlsym(lib, "AAudioStreamBuilder_setFormat"));
        result.setPerformanceMode = reinterpret_cast<AAudioApi::SetIntFn>(dlsym(lib, "AAudioStreamBuilder_setPerformanceMode"));
        result.setDataCallback = reinterpret_cast<AAudioApi::SetCallbackFn>(dlsym(lib, "AAudioStreamBuilder_setDataCallback"));
        result.openStream = reinterpret_cast<AAudioApi::OpenStreamFn>(dlsym(lib, "AAudioStreamBuilder_openStream"));
        result.requestStart = reinterpret_cast<AAudioApi::StreamOpFn>(dlsym(lib, "AAudioStream_requestStart"));
        result.requestStop = reinterpret_cast<AAudioApi::StreamOpFn>(dlsym(lib, "AAudioStream_requestStop"));
        result.closeStream = reinterpret_cast<AAudioApi::StreamOpFn>(dlsym(lib, "AAudioStream_close"));
        result.getSampleRate = reinterpret_cast<AAudioApi::GetIntFn>(dlsym(lib, "AAudioStream_getSampleRate"));
#endif
        return result;
    }();
    return api;
}

} // namespace

struct ReplayVoice::AudioOutputImpl {
    AAudioStream* stream{};
    std::int32_t actualSampleRate{static_cast<std::int32_t>(ReplayVoice::SampleRate)};
};

std::filesystem::path voiceReplayPath(const std::filesystem::path& replayPath) {
    auto out = replayPath;
    out.replace_extension(".replayvoice");
    return out;
}

void ReplayVoice::MixerState::reset() {
    channels.clear();
    reverbDelayL.assign(2048, 0.0f);
    reverbDelayR.assign(2560, 0.0f);
    reverbCursor = 0;
    cursorTick = 0.0;
    cursorValid = false;
}

ReplayVoice& ReplayVoice::get() {
    static ReplayVoice instance;
    return instance;
}

ReplayVoice::ReplayVoice() : mAudioOutput(std::make_unique<AudioOutputImpl>()) {
    mLiveMixer.reset();
    mExportMixer.reset();
}

ReplayVoice::~ReplayVoice() {
    shutdown();
}

std::string ReplayVoice::normalizePlayerName(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    for (std::size_t i = 0; i < name.size();) {
        const unsigned char b = static_cast<unsigned char>(name[i]);
        // Strip Minecraft formatting codes (§x)
        if (b == 0xC2 && i + 2 < name.size() && static_cast<unsigned char>(name[i + 1]) == 0xA7) {
            i += 3;
            continue;
        }
        // Strip VoiceCraft PUA speaking icons (U+F000..U+F00F -> EF 80 80..8F)
        if (b == 0xEF && i + 2 < name.size() && static_cast<unsigned char>(name[i + 1]) == 0x80) {
            i += 3;
            continue;
        }
        if (b < 0x20 || b == 0x7F) {
            ++i;
            continue;
        }
        if (b >= 'A' && b <= 'Z') out.push_back(static_cast<char>(b - 'A' + 'a'));
        else out.push_back(static_cast<char>(b));
        ++i;
    }
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

ReplayVoice::ListenerPose ReplayVoice::listenerPoseFromAngles(
    const bedrocktools::sdk::Vec3& position,
    float yawDegrees,
    float pitchDegrees,
    float rollDegrees
) {
    const float yawRad = yawDegrees * DegToRad;
    const float pitchRad = pitchDegrees * DegToRad;
    const float sinYaw = std::sin(yawRad);
    const float cosYaw = std::cos(yawRad);
    const float sinPitch = std::sin(pitchRad);
    const float cosPitch = std::cos(pitchRad);

    bedrocktools::sdk::Vec3 right{-cosYaw, 0.0f, -sinYaw};
    bedrocktools::sdk::Vec3 up{-sinYaw * sinPitch, cosPitch, cosYaw * sinPitch};
    bedrocktools::sdk::Vec3 forward{-sinYaw * cosPitch, -sinPitch, cosYaw * cosPitch};

    if (std::abs(rollDegrees) > 0.001f) {
        const float rollRad = rollDegrees * DegToRad;
        const float c = std::cos(rollRad);
        const float s = std::sin(rollRad);
        const auto oldRight = right;
        right = {
            oldRight.x * c + up.x * s,
            oldRight.y * c + up.y * s,
            oldRight.z * c + up.z * s
        };
    }

    ListenerPose pose;
    pose.position = position;
    pose.forward = forward;
    pose.right = right;
    pose.valid = std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
    return pose;
}

void ReplayVoice::loadSettingsLocked() {
    if (mConfigDir.empty()) return;
    const auto path = mConfigDir / "voice-replay.txt";
    std::ifstream in(path);
    if (!in) return;
    std::string key;
    while (in >> key) {
        if (key == "port") {
            unsigned p{};
            if (in >> p && p >= 1024 && p <= 65535) mBridgePort = static_cast<std::uint16_t>(p);
        } else if (key == "volume") {
            float v{};
            if (in >> v && std::isfinite(v)) mMasterVolume.store(std::clamp(v, 0.0f, 2.0f), std::memory_order_release);
        } else if (key == "range") {
            float r{};
            if (in >> r && std::isfinite(r)) mProximityRange.store(std::clamp(r, 8.0f, 128.0f), std::memory_order_release);
        } else if (key == "acoustics") {
            int a{};
            if (in >> a) mWallAcoustics.store(a != 0, std::memory_order_release);
        } else if (key == "bind") {
            std::string addr;
            if (in >> addr && !addr.empty()) mBindAddress = addr;
        }
    }
}

void ReplayVoice::saveSettings() {
    std::filesystem::path path;
    std::string bindAddr;
    std::uint16_t port{};
    {
        std::scoped_lock lock(mConfigMutex);
        if (mConfigDir.empty()) return;
        path = mConfigDir / "voice-replay.txt";
        bindAddr = mBindAddress;
        port = mBridgePort;
    }
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return;
        out << "port " << port << '\n';
        out << "bind " << bindAddr << '\n';
        out << "volume " << mMasterVolume.load(std::memory_order_acquire) << '\n';
        out << "range " << mProximityRange.load(std::memory_order_acquire) << '\n';
        out << "acoustics " << (mWallAcoustics.load(std::memory_order_acquire) ? 1 : 0) << '\n';
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) std::filesystem::remove(tmp, ec);
}

void ReplayVoice::startNetworkBridge(const std::filesystem::path& configDir) {
    {
        std::scoped_lock lock(mConfigMutex);
        mConfigDir = configDir;
        loadSettingsLocked();
    }
    if (mBridgeRunning.exchange(true, std::memory_order_acq_rel)) return;

#if defined(__ANDROID__) || defined(__linux__)
    const int sock = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        mBridgeRunning.store(false, std::memory_order_release);
        return;
    }
    int reuse = 1;
    ::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    int rcvBuf = 256 * 1024;
    ::setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &rcvBuf, sizeof(rcvBuf));

    sockaddr_in addr{};
    std::string bindAddrCopy;
    std::uint16_t portCopy = DefaultBridgePort;
    addr.sin_family = AF_INET;
    {
        std::scoped_lock lock(mConfigMutex);
        bindAddrCopy = mBindAddress;
        portCopy = mBridgePort;
    }
    addr.sin_port = htons(portCopy);
    if (::inet_pton(AF_INET, bindAddrCopy.c_str(), &addr.sin_addr) != 1) {
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }
    if (::bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(sock);
        mBridgeRunning.store(false, std::memory_order_release);
        bedrockreplay::compat::VersionProfile::get().appendDiagnosticLine(
            "[Voice] UDP bridge bind failed on port " + std::to_string(portCopy));
        return;
    }
    mUdpSocket = sock;
    mBridgeThread = std::thread([this] { networkLoop(); });
    bedrockreplay::compat::VersionProfile::get().appendDiagnosticLine(
        "[Voice] VoiceCraft UDP bridge listening on " + bindAddrCopy + ":" + std::to_string(portCopy));
#else
    mBridgeRunning.store(false, std::memory_order_release);
#endif
}

void ReplayVoice::shutdown() {
    closePlayback();
    finishRecording(false);
    if (mBridgeRunning.exchange(false, std::memory_order_acq_rel)) {
        // Join worker thread first (poll timeout is 50ms) so mUdpSocket is never closed while in use
        if (mBridgeThread.joinable()) mBridgeThread.join();
#if defined(__ANDROID__) || defined(__linux__)
        if (mUdpSocket >= 0) {
            ::close(mUdpSocket);
            mUdpSocket = -1;
        }
#endif
    }
}

void ReplayVoice::networkLoop() {
#if defined(__ANDROID__) || defined(__linux__)
    std::vector<std::uint8_t> buffer(32768);
    while (mBridgeRunning.load(std::memory_order_acquire)) {
        const int sock = mUdpSocket;
        if (sock < 0) break;
        pollfd pfd{};
        pfd.fd = sock;
        pfd.events = POLLIN;
        const int ready = ::poll(&pfd, 1, 50);
        if (ready <= 0) continue;
        if ((pfd.revents & POLLIN) == 0) continue;
        sockaddr_in peer{};
        socklen_t peerLen = sizeof(peer);
        const ssize_t received = ::recvfrom(
            sock,
            buffer.data(),
            buffer.size(),
            0,
            reinterpret_cast<sockaddr*>(&peer),
            &peerLen
        );
        if (received >= 4) {
            handleUdpDatagram(buffer.data(), static_cast<std::size_t>(received), &peer, static_cast<std::size_t>(peerLen));
        }
    }
#endif
}

void ReplayVoice::handleUdpDatagram(
    const std::uint8_t* data,
    std::size_t size,
    const void* peerAddr,
    std::size_t peerLen
) {
    if (!data || size < 4) return;

    // Status probe: "VCRQ" -> replies "VCRS" (16 bytes)
    if (std::memcmp(data, "VCRQ", 4) == 0) {
#if defined(__ANDROID__) || defined(__linux__)
        if (mUdpSocket >= 0 && peerAddr && peerLen >= sizeof(sockaddr_in)) {
            std::array<std::uint8_t, 16> reply{};
            reply[0] = 'V'; reply[1] = 'C'; reply[2] = 'R'; reply[3] = 'S';
            const bool rec = mRecordingActive.load(std::memory_order_acquire);
            const bool paused = mRecordingPaused.load(std::memory_order_acquire);
            reply[4] = rec ? (paused ? 2u : 1u) : 0u;
            reply[5] = 1u; // protocol version
            std::uint16_t speakers = 0;
            std::uint32_t tick = 0;
            {
                std::scoped_lock lock(mRecordMutex);
                speakers = static_cast<std::uint16_t>(std::min<std::size_t>(mRecordSpeakers.size(), 65535));
                tick = static_cast<std::uint32_t>(mRecordTick);
            }
            reply[6] = static_cast<std::uint8_t>(speakers & 0xFF);
            reply[7] = static_cast<std::uint8_t>((speakers >> 8) & 0xFF);
            reply[8] = static_cast<std::uint8_t>(tick & 0xFF);
            reply[9] = static_cast<std::uint8_t>((tick >> 8) & 0xFF);
            reply[10] = static_cast<std::uint8_t>((tick >> 16) & 0xFF);
            reply[11] = static_cast<std::uint8_t>((tick >> 24) & 0xFF);
            const std::uint32_t sr = SampleRate;
            reply[12] = static_cast<std::uint8_t>(sr & 0xFF);
            reply[13] = static_cast<std::uint8_t>((sr >> 8) & 0xFF);
            reply[14] = static_cast<std::uint8_t>((sr >> 16) & 0xFF);
            reply[15] = static_cast<std::uint8_t>((sr >> 24) & 0xFF);
            ::sendto(mUdpSocket, reply.data(), reply.size(), 0,
                static_cast<const sockaddr*>(peerAddr), static_cast<socklen_t>(peerLen));
        }
#endif
        return;
    }

    // Voice audio packet: "VCRV"
    if (size < 19 || std::memcmp(data, "VCRV", 4) != 0) return;
    const std::uint8_t version = data[4];
    if (version != 1) return;
    const std::uint8_t flags = data[5];
    const std::uint16_t sampleRate = readU16LE(data + 6);
    // [8..11] sequence (reserved for future jitter/reorder diagnostics)
    const std::uint16_t fxId = readU16LE(data + 12);
    const std::uint16_t rangeBlocks = readU16LE(data + 14);
    const std::uint8_t nameLen = data[16];
    const std::uint16_t sampleCount = readU16LE(data + 17);

    if (sampleRate < 8000 || sampleRate > 96000 || nameLen == 0 || nameLen > 64 || sampleCount == 0 || sampleCount > 4800) {
        return;
    }
    const bool isFloat = (flags & UdpFlagFloat32) != 0;
    const std::size_t sampleBytes = static_cast<std::size_t>(sampleCount) * (isFloat ? 4u : 2u);
    if (19u + nameLen + sampleBytes > size) return;

    const std::string_view speakerName(reinterpret_cast<const char*>(data + 19), nameLen);
    const std::uint8_t* pcmPtr = data + 19 + nameLen;

    mPacketsReceived.fetch_add(1, std::memory_order_relaxed);
    mLastPacketTimeMs.store(monotonicNowMs(), std::memory_order_release);
    {
        std::scoped_lock infoLock(mBridgeInfoMutex);
        mLastSpeakerName.assign(speakerName.data(), speakerName.size());
    }

    if (!mRecordingActive.load(std::memory_order_acquire) || mRecordingPaused.load(std::memory_order_acquire)) {
        return;
    }

    std::vector<float> mono(sampleCount);
    if (isFloat) {
        for (std::size_t i = 0; i < sampleCount; ++i) {
            float sample = 0.0f;
            std::memcpy(&sample, pcmPtr + i * 4, sizeof(float));
            mono[i] = std::isfinite(sample) ? std::clamp(sample, -1.0f, 1.0f) : 0.0f;
        }
    } else {
        for (std::size_t i = 0; i < sampleCount; ++i) {
            const auto raw = static_cast<std::int16_t>(readU16LE(pcmPtr + i * 2));
            mono[i] = static_cast<float>(raw) / 32768.0f;
        }
    }

    const bool spatial3D = (flags & UdpFlagAmbient2D) == 0;
    const float range = rangeBlocks > 0 ? static_cast<float>(rangeBlocks)
        : mProximityRange.load(std::memory_order_acquire);

    std::scoped_lock lock(mRecordMutex);
    if (!mRecordingActive.load(std::memory_order_relaxed) || mRecordingPaused.load(std::memory_order_relaxed)) {
        return;
    }
    ingestSpeakerPcmLocked(speakerName, mono.data(), mono.size(), sampleRate, spatial3D, fxId, range);
}

std::uint16_t ReplayVoice::findOrAddRecordingSpeakerLocked(
    std::string_view rawName,
    bool spatial3D,
    float rangeBlocks
) {
    const std::string normalized = normalizePlayerName(rawName);
    const std::string key = normalized.empty() ? "speaker" : normalized;
    if (const auto it = mRecordSpeakerIndex.find(key); it != mRecordSpeakerIndex.end()) {
        return it->second;
    }
    if (mRecordSpeakers.size() >= MaxSpeakers) return 0;
    const auto id = static_cast<std::uint16_t>(mRecordSpeakers.size());
    SpeakerRecord rec;
    rec.id = id;
    rec.name = std::string(rawName);
    rec.normalizedName = key;
    rec.spatial3D = spatial3D;
    rec.defaultRange = std::clamp(rangeBlocks, 8.0f, 128.0f);
    mRecordSpeakers.push_back(std::move(rec));
    mRecordSpeakerIndex.emplace(key, id);
    return id;
}

void ReplayVoice::ingestSpeakerPcmLocked(
    std::string_view rawName,
    const float* monoSamples,
    std::size_t sampleCount,
    std::uint32_t inputSampleRate,
    bool spatial3D,
    std::uint16_t fxId,
    float rangeBlocks
) {
    if (!monoSamples || sampleCount == 0 || mRecordChunks.size() >= MaxChunks) return;

    // Resample to internal 48kHz if needed
    std::vector<std::int16_t> pcm48;
    if (inputSampleRate == SampleRate) {
        pcm48.resize(sampleCount);
        for (std::size_t i = 0; i < sampleCount; ++i) {
            pcm48[i] = static_cast<std::int16_t>(std::clamp(monoSamples[i] * 32767.0f, -32768.0f, 32767.0f));
        }
    } else {
        const double ratio = static_cast<double>(SampleRate) / static_cast<double>(inputSampleRate);
        const std::size_t outCount = std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(sampleCount * ratio)));
        pcm48.resize(outCount);
        for (std::size_t i = 0; i < outCount; ++i) {
            const double srcPos = static_cast<double>(i) / ratio;
            const std::size_t idx0 = std::min(sampleCount - 1, static_cast<std::size_t>(srcPos));
            const std::size_t idx1 = std::min(sampleCount - 1, idx0 + 1);
            const float frac = static_cast<float>(srcPos - static_cast<double>(idx0));
            const float sample = monoSamples[idx0] * (1.0f - frac) + monoSamples[idx1] * frac;
            pcm48[i] = static_cast<std::int16_t>(std::clamp(sample * 32767.0f, -32768.0f, 32767.0f));
        }
    }

    const std::uint16_t speakerId = findOrAddRecordingSpeakerLocked(rawName, spatial3D, rangeBlocks);
    const auto elapsedMs = mRecordTickAt != std::chrono::steady_clock::time_point{}
        ? std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - mRecordTickAt).count()
        : 0;
    const std::uint32_t baseTick = static_cast<std::uint32_t>(std::min<std::uint64_t>(mRecordTick, std::numeric_limits<std::uint32_t>::max()));
    const std::uint16_t baseSubMs = static_cast<std::uint16_t>(std::clamp<std::int64_t>(elapsedMs, 0, 49));

    std::size_t offset = 0;
    while (offset < pcm48.size() && mRecordChunks.size() < MaxChunks) {
        const std::size_t take = std::min<std::size_t>(ChunkFrameSize, pcm48.size() - offset);
        const std::uint64_t extraMs = (offset * 1000ull) / SampleRate;
        const std::uint64_t totalSubMs = baseSubMs + extraMs;
        VoiceChunk chunk;
        chunk.startTick = baseTick + static_cast<std::uint32_t>(totalSubMs / 50ull);
        chunk.subTickMs = static_cast<std::uint16_t>(totalSubMs % 50ull);
        chunk.speakerId = speakerId;
        chunk.flags = (spatial3D ? ChunkFlagSpatial3D : ChunkFlagAmbient2D)
            | ChunkFlagImaAdpcm
            | (fxId != 0 ? ChunkFlagHasFx : 0u);
        chunk.fxId = fxId;
        chunk.sampleCount = static_cast<std::uint32_t>(take);
        chunk.payload = encodeImaAdpcm(pcm48.data() + offset, take);
        mRecordChunks.push_back(std::move(chunk));
        mChunksRecorded.fetch_add(1, std::memory_order_relaxed);
        offset += take;
    }
}

void ReplayVoice::beginRecording(const std::filesystem::path& finalReplayPath) {
    std::scoped_lock lock(mRecordMutex);
    mRecordFinalPath = voiceReplayPath(finalReplayPath);
    mRecordTempPath = mRecordFinalPath;
    mRecordTempPath += ".tmp";
    mRecordTick = 0;
    mRecordTickAt = std::chrono::steady_clock::now();
    mRecordSpeakers.clear();
    mRecordSpeakerIndex.clear();
    mRecordChunks.clear();
    mChunksRecorded.store(0, std::memory_order_release);
    mRecordingPaused.store(false, std::memory_order_release);
    mRecordingActive.store(!finalReplayPath.empty(), std::memory_order_release);
}

void ReplayVoice::setRecordingPaused(bool paused) {
    mRecordingPaused.store(paused, std::memory_order_release);
}

void ReplayVoice::onRecordTick(std::uint64_t tick) {
    if (!mRecordingActive.load(std::memory_order_acquire)) return;
    std::scoped_lock lock(mRecordMutex);
    mRecordTick = tick;
    mRecordTickAt = std::chrono::steady_clock::now();
}

void ReplayVoice::finishRecording(bool commit) {
    std::filesystem::path finalPath;
    std::filesystem::path tempPath;
    std::vector<SpeakerRecord> speakers;
    std::vector<VoiceChunk> chunks;
    {
        std::scoped_lock lock(mRecordMutex);
        mRecordingActive.store(false, std::memory_order_release);
        mRecordingPaused.store(false, std::memory_order_release);
        finalPath = std::move(mRecordFinalPath);
        tempPath = std::move(mRecordTempPath);
        speakers = std::move(mRecordSpeakers);
        chunks = std::move(mRecordChunks);
        mRecordSpeakerIndex.clear();
    }
    std::error_code ec;
    if (!commit || finalPath.empty() || chunks.empty()) {
        if (!tempPath.empty()) std::filesystem::remove(tempPath, ec);
        return;
    }
    std::sort(chunks.begin(), chunks.end(), [](const VoiceChunk& a, const VoiceChunk& b) {
        if (a.startTick != b.startTick) return a.startTick < b.startTick;
        return a.subTickMs < b.subTickMs;
    });
    if (writeVoiceFile(tempPath, speakers, chunks)) {
        std::filesystem::rename(tempPath, finalPath, ec);
        if (ec) {
            ec.clear();
            std::filesystem::remove(finalPath, ec);
            ec.clear();
            std::filesystem::rename(tempPath, finalPath, ec);
        }
    }
    if (ec) std::filesystem::remove(tempPath, ec);
}

bool ReplayVoice::isRecording() const noexcept {
    return mRecordingActive.load(std::memory_order_acquire);
}

bool ReplayVoice::writeVoiceFile(
    const std::filesystem::path& path,
    const std::vector<SpeakerRecord>& speakers,
    const std::vector<VoiceChunk>& chunks
) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(VoiceFileMagic.data(), static_cast<std::streamsize>(VoiceFileMagic.size()));
    const std::uint32_t version = VoiceFileVersion;
    const std::uint32_t sampleRate = SampleRate;
    const auto speakerCount = static_cast<std::uint32_t>(speakers.size());
    const auto chunkCount = static_cast<std::uint32_t>(chunks.size());
    if (!writePod(out, version) || !writePod(out, sampleRate)
        || !writePod(out, speakerCount) || !writePod(out, chunkCount)) {
        return false;
    }
    for (const auto& sp : speakers) {
        const std::uint8_t flags = sp.spatial3D ? 1u : 2u;
        const std::uint8_t reserved = 0;
        const auto nameLen = static_cast<std::uint16_t>(std::min<std::size_t>(sp.name.size(), 256));
        if (!writePod(out, sp.id) || !writePod(out, flags) || !writePod(out, reserved)
            || !writePod(out, sp.defaultRange) || !writePod(out, nameLen)) {
            return false;
        }
        if (nameLen > 0) out.write(sp.name.data(), nameLen);
    }
    for (const auto& ch : chunks) {
        const auto payloadBytes = static_cast<std::uint32_t>(ch.payload.size());
        if (!writePod(out, ch.startTick) || !writePod(out, ch.subTickMs)
            || !writePod(out, ch.speakerId) || !writePod(out, ch.flags)
            || !writePod(out, ch.fxId) || !writePod(out, ch.sampleCount)
            || !writePod(out, payloadBytes)) {
            return false;
        }
        if (payloadBytes > 0) {
            out.write(reinterpret_cast<const char*>(ch.payload.data()), static_cast<std::streamsize>(payloadBytes));
        }
    }
    return static_cast<bool>(out);
}

bool ReplayVoice::readVoiceFile(
    const std::filesystem::path& path,
    std::vector<SpeakerRecord>& speakers,
    std::vector<VoiceChunk>& chunks
) {
    speakers.clear();
    chunks.clear();
    std::error_code ec;
    if (path.empty() || !std::filesystem::is_regular_file(path, ec)) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;

    std::array<char, 8> magic{};
    in.read(magic.data(), static_cast<std::streamsize>(magic.size()));
    std::uint32_t version{}, sampleRate{}, speakerCount{}, chunkCount{};
    if (!in || magic != VoiceFileMagic || !readPod(in, version) || !readPod(in, sampleRate)
        || !readPod(in, speakerCount) || !readPod(in, chunkCount)) {
        return false;
    }
    if (version != VoiceFileVersion || sampleRate != SampleRate
        || speakerCount > MaxSpeakers || chunkCount > MaxChunks) {
        return false;
    }

    speakers.reserve(speakerCount);
    for (std::uint32_t i = 0; i < speakerCount; ++i) {
        SpeakerRecord sp;
        std::uint8_t flags{};
        std::uint8_t reserved{};
        std::uint16_t nameLen{};
        if (!readPod(in, sp.id) || !readPod(in, flags) || !readPod(in, reserved)
            || !readPod(in, sp.defaultRange) || !readPod(in, nameLen) || nameLen > 256) {
            return false;
        }
        sp.name.resize(nameLen);
        if (nameLen > 0 && !in.read(sp.name.data(), nameLen)) return false;
        sp.spatial3D = (flags & 2u) == 0;
        if (!std::isfinite(sp.defaultRange) || sp.defaultRange < 4.0f || sp.defaultRange > 256.0f) {
            sp.defaultRange = 48.0f;
        }
        sp.normalizedName = normalizePlayerName(sp.name);
        speakers.push_back(std::move(sp));
    }

    chunks.reserve(chunkCount);
    for (std::uint32_t i = 0; i < chunkCount; ++i) {
        VoiceChunk ch;
        std::uint32_t payloadBytes{};
        if (!readPod(in, ch.startTick) || !readPod(in, ch.subTickMs)
            || !readPod(in, ch.speakerId) || !readPod(in, ch.flags)
            || !readPod(in, ch.fxId) || !readPod(in, ch.sampleCount)
            || !readPod(in, payloadBytes)) {
            return false;
        }
        if (ch.sampleCount == 0 || ch.sampleCount > 4800 || payloadBytes > 32768) return false;
        ch.payload.resize(payloadBytes);
        if (payloadBytes > 0 && !in.read(reinterpret_cast<char*>(ch.payload.data()), static_cast<std::streamsize>(payloadBytes))) {
            return false;
        }
        chunks.push_back(std::move(ch));
    }

    std::sort(chunks.begin(), chunks.end(), [](const VoiceChunk& a, const VoiceChunk& b) {
        if (a.startTick != b.startTick) return a.startTick < b.startTick;
        return a.subTickMs < b.subTickMs;
    });
    return true;
}

bool ReplayVoice::openPlayback(const std::filesystem::path& replayPath) {
    closePlayback();
    std::vector<SpeakerRecord> speakers;
    std::vector<VoiceChunk> chunks;
    const auto vpath = voiceReplayPath(replayPath);
    const bool loaded = readVoiceFile(vpath, speakers, chunks);
    bool hasChunks = false;
    {
        std::scoped_lock lock(mPlaybackDataMutex);
        mPlaybackReplayPath = replayPath;
        if (loaded) {
            mPlaySpeakers = std::move(speakers);
            mPlayChunks = std::move(chunks);
        } else {
            mPlaySpeakers.clear();
            mPlayChunks.clear();
        }
        mLiveMixer.reset();
        hasChunks = loaded && !mPlayChunks.empty();
    }
    {
        std::scoped_lock lock(mSceneMutex);
        mScene = SceneSnapshot{};
        if (hasChunks) {
            startAudioOutputLocked();
        }
    }
    return loaded;
}

void ReplayVoice::closePlayback() {
    {
        std::scoped_lock lock(mSceneMutex);
        stopAudioOutputLocked();
        mScene = SceneSnapshot{};
    }
    {
        std::scoped_lock lock(mPlaybackDataMutex);
        mLiveMixer.reset();
        mPlaybackReplayPath.clear();
        mPlaySpeakers.clear();
        mPlayChunks.clear();
    }
}

void ReplayVoice::startAudioOutputLocked() {
#if defined(__ANDROID__)
    if (mAudioOutput->stream) return;
    const auto& api = loadAAudioApi();
    if (!api.ready()) return;

    AAudioStreamBuilder* builder = nullptr;
    if (api.createBuilder(&builder) != 0 || !builder) return;
    api.setDirection(builder, 0); // AAUDIO_DIRECTION_OUTPUT
    if (api.setSharingMode) api.setSharingMode(builder, 1); // AAUDIO_SHARING_MODE_SHARED
    api.setSampleRate(builder, static_cast<std::int32_t>(SampleRate));
    api.setChannelCount(builder, 2);
    api.setFormat(builder, 2); // AAUDIO_FORMAT_PCM_FLOAT
    if (api.setPerformanceMode) api.setPerformanceMode(builder, 12); // AAUDIO_PERFORMANCE_MODE_LOW_LATENCY
    api.setDataCallback(builder, [](AAudioStream*, void* userData, void* audioData, std::int32_t numFrames) -> std::int32_t {
        if (userData && audioData && numFrames > 0) {
            static_cast<ReplayVoice*>(userData)->audioDataCallback(
                static_cast<float*>(audioData), static_cast<std::size_t>(numFrames));
        }
        return 0; // AAUDIO_CALLBACK_RESULT_CONTINUE
    }, this);

    AAudioStream* stream = nullptr;
    const std::int32_t openResult = api.openStream(builder, &stream);
    api.deleteBuilder(builder);
    if (openResult != 0 || !stream) return;

    if (api.getSampleRate) {
        const std::int32_t actual = api.getSampleRate(stream);
        if (actual >= 8000 && actual <= 192000) mAudioOutput->actualSampleRate = actual;
    }
    if (api.requestStart(stream) != 0) {
        api.closeStream(stream);
        return;
    }
    mAudioOutput->stream = stream;
#endif
}

void ReplayVoice::stopAudioOutputLocked() {
#if defined(__ANDROID__)
    if (!mAudioOutput || !mAudioOutput->stream) return;
    const auto& api = loadAAudioApi();
    AAudioStream* stream = mAudioOutput->stream;
    mAudioOutput->stream = nullptr;
    if (api.ready()) {
        api.requestStop(stream);
        api.closeStream(stream);
    }
#endif
}

void ReplayVoice::updatePlaybackScene(
    double renderTick,
    bool playing,
    bool muted,
    bool exporting,
    float playbackSpeed,
    const ListenerPose& listener,
    std::vector<SpeakerSpatialState> speakers
) {
    bool needStart = false;
    {
        std::scoped_lock dataLock(mPlaybackDataMutex);
        needStart = !mPlayChunks.empty();
    }
    std::scoped_lock lock(mSceneMutex);
    mScene.renderTick = renderTick;
    mScene.playing = playing;
    mScene.muted = muted;
    mScene.exporting = exporting;
    mScene.playbackSpeed = std::clamp(playbackSpeed, 0.1f, 8.0f);
    mScene.listener = listener;
    mScene.speakers = std::move(speakers);
    if (needStart && !exporting && !mAudioOutput->stream) {
        startAudioOutputLocked();
    }
}

void ReplayVoice::audioDataCallback(float* output, std::size_t frameCount) {
    std::fill(output, output + frameCount * 2, 0.0f);

    SceneSnapshot sceneCopy;
    std::int32_t outRate = static_cast<std::int32_t>(SampleRate);
    {
        std::unique_lock<std::mutex> lock(mSceneMutex, std::try_to_lock);
        if (!lock.owns_lock()) return;
        sceneCopy = mScene;
        outRate = mAudioOutput ? mAudioOutput->actualSampleRate : static_cast<std::int32_t>(SampleRate);
    }

    std::unique_lock<std::mutex> dataLock(mPlaybackDataMutex, std::try_to_lock);
    if (!dataLock.owns_lock()) return;
    if (!sceneCopy.playing || sceneCopy.muted || sceneCopy.exporting || mPlayChunks.empty()) {
        mLiveMixer.cursorValid = false;
        return;
    }

    const double ticksPerSample = (20.0 * static_cast<double>(sceneCopy.playbackSpeed))
        / static_cast<double>(std::max(8000, outRate));
    if (!mLiveMixer.cursorValid || std::abs(mLiveMixer.cursorTick - sceneCopy.renderTick) > 2.5) {
        mLiveMixer.cursorTick = sceneCopy.renderTick;
        mLiveMixer.cursorValid = true;
    } else {
        // Gentle drift correction so audio stays locked to replay timeline without audible clicks
        mLiveMixer.cursorTick += (sceneCopy.renderTick - mLiveMixer.cursorTick) * 0.08;
    }
    const double startTick = mLiveMixer.cursorTick;
    mLiveMixer.cursorTick += ticksPerSample * static_cast<double>(frameCount);
    mixStereoBlockLocked(startTick, ticksPerSample, output, frameCount, sceneCopy, mLiveMixer);
}

void ReplayVoice::mixStereoBlockLocked(
    double startTick,
    double ticksPerSample,
    float* outInterleavedLR,
    std::size_t frameCount,
    const SceneSnapshot& scene,
    MixerState& state
) const {
    if (mPlayChunks.empty() || frameCount == 0 || ticksPerSample <= 0.0) return;

    const double endTick = startTick + ticksPerSample * static_cast<double>(frameCount);
    // Find first chunk that could overlap [startTick, endTick]. Chunks are at most ~2 ticks long.
    const double searchTick = std::max(0.0, startTick - 3.0);
    auto it = std::lower_bound(mPlayChunks.begin(), mPlayChunks.end(), searchTick,
        [](const VoiceChunk& c, double t) { return c.startTickExact() < t; });

    const float masterVol = mMasterVolume.load(std::memory_order_acquire);
    const float globalRange = mProximityRange.load(std::memory_order_acquire);
    const bool acousticsOn = mWallAcoustics.load(std::memory_order_acquire);
    if (masterVol <= 0.001f) return;

    std::array<std::int16_t, 4800> decoded{};
    std::vector<float> reverbInL;
    std::vector<float> reverbInR;
    if (acousticsOn && !state.reverbDelayL.empty() && !state.reverbDelayR.empty()) {
        reverbInL.assign(frameCount, 0.0f);
        reverbInR.assign(frameCount, 0.0f);
    }

    for (; it != mPlayChunks.end(); ++it) {
        const auto& chunk = *it;
        const double chunkStart = chunk.startTickExact();
        if (chunkStart >= endTick) break;
        const double chunkEnd = chunk.endTickExact();
        if (chunkEnd <= startTick) continue;

        // Resolve speaker record & spatial position
        const SpeakerRecord* sp = chunk.speakerId < mPlaySpeakers.size() ? &mPlaySpeakers[chunk.speakerId] : nullptr;
        const bool isSpatial = (chunk.flags & ChunkFlagAmbient2D) == 0 && (!sp || sp->spatial3D);

        float targetGain = masterVol;
        float targetPan = 0.0f;
        float occlusion = 0.0f;

        if (isSpatial && scene.listener.valid && sp) {
            const SpeakerSpatialState* matched = nullptr;
            for (const auto& candidate : scene.speakers) {
                if (!candidate.available) continue;
                if (candidate.normalizedName == sp->normalizedName) {
                    matched = &candidate;
                    break;
                }
            }
            if (!matched && !scene.speakers.empty()) {
                // Fallback match for recording player if speaker name was local/default
                if (sp->normalizedName == "local" || sp->normalizedName == "you" || sp->normalizedName == "self") {
                    for (const auto& candidate : scene.speakers) {
                        if (candidate.available && candidate.isRecordingPlayer) {
                            matched = &candidate;
                            break;
                        }
                    }
                }
            }

            if (matched) {
                const float dx = matched->position.x - scene.listener.position.x;
                const float dy = matched->position.y - scene.listener.position.y;
                const float dz = matched->position.z - scene.listener.position.z;
                const float distSq = dx * dx + dy * dy + dz * dz;
                const float dist = std::sqrt(std::max(0.0f, distSq));
                const float speakerBaseRange = (sp && sp->defaultRange > 0.0f) ? sp->defaultRange : 48.0f;
                const float maxRange = std::clamp(speakerBaseRange * (globalRange / 48.0f), 4.0f, 256.0f);
                if (dist >= maxRange) continue;

                float atten = 1.0f;
                if (dist > 1.5f) {
                    const float t = std::clamp((dist - 1.5f) / (maxRange - 1.5f), 0.0f, 1.0f);
                    atten = std::pow(1.0f - t, 1.65f);
                }

                if (dist > 0.01f) {
                    const float invD = 1.0f / dist;
                    const float nx = dx * invD;
                    const float ny = dy * invD;
                    const float nz = dz * invD;
                    float pan = nx * scene.listener.right.x + ny * scene.listener.right.y + nz * scene.listener.right.z;
                    pan = std::clamp(pan, -1.0f, 1.0f);
                    if (dist < 1.5f) pan *= (dist / 1.5f);
                    targetPan = pan;

                    // Subtle front/back HRTF cue
                    const float frontDot = nx * scene.listener.forward.x + ny * scene.listener.forward.y + nz * scene.listener.forward.z;
                    if (frontDot < 0.0f) atten *= (1.0f + 0.12f * frontDot);
                }

                if (acousticsOn) {
                    occlusion = std::clamp(matched->occlusion, 0.0f, 1.0f);
                    atten *= (1.0f - 0.50f * occlusion);
                }
                targetGain = masterVol * atten;
            } else {
                // Speaker not currently spawned near camera
                continue;
            }
        }

        if (targetGain <= 0.0005f) continue;

        // Decode chunk into stack buffer (zero heap allocation!)
        std::size_t decodedCount = 0;
        const std::size_t targetSamples = std::min<std::size_t>(chunk.sampleCount, decoded.size());
        if ((chunk.flags & ChunkFlagImaAdpcm) != 0) {
            decodedCount = decodeImaAdpcm(chunk.payload.data(), chunk.payload.size(), decoded.data(), targetSamples);
        } else {
            decodedCount = std::min(targetSamples, chunk.payload.size() / 2);
            for (std::size_t k = 0; k < decodedCount; ++k) {
                decoded[k] = static_cast<std::int16_t>(readU16LE(chunk.payload.data() + k * 2));
            }
        }
        if (decodedCount == 0) continue;

        auto& chState = state.channels[chunk.speakerId];
        if (!chState.initialized) {
            chState.smoothedGain = targetGain;
            chState.smoothedPan = targetPan;
            chState.lowPassState = 0.0f;
            chState.initialized = true;
        }
        const float lpAlpha = acousticsOn ? (1.0f - 0.89f * occlusion) : 1.0f;
        const float reverbSend = acousticsOn ? (0.06f + 0.22f * occlusion) : 0.0f;
        const double samplesPerTick = static_cast<double>(SampleRate) / 20.0;

        for (std::size_t f = 0; f < frameCount; ++f) {
            const double curTick = startTick + static_cast<double>(f) * ticksPerSample;
            if (curTick < chunkStart || curTick >= chunkEnd) continue;
            const double samplePos = (curTick - chunkStart) * samplesPerTick;
            if (samplePos < 0.0 || samplePos >= static_cast<double>(decodedCount)) continue;

            const std::size_t idx0 = static_cast<std::size_t>(samplePos);
            const std::size_t idx1 = std::min(decodedCount - 1, idx0 + 1);
            const float frac = static_cast<float>(samplePos - static_cast<double>(idx0));
            float sample = (static_cast<float>(decoded[idx0]) * (1.0f - frac)
                + static_cast<float>(decoded[idx1]) * frac) * (1.0f / 32768.0f);

            // Smooth gain & pan per sample to eliminate zipper noise
            chState.smoothedGain += (targetGain - chState.smoothedGain) * 0.015f;
            chState.smoothedPan += (targetPan - chState.smoothedPan) * 0.015f;

            // Single-pole acoustic occlusion low-pass filter
            chState.lowPassState += lpAlpha * (sample - chState.lowPassState);
            const float filtered = chState.lowPassState * chState.smoothedGain;

            // Constant-power stereo pan law
            const float angle = (chState.smoothedPan + 1.0f) * (Pi * 0.25f);
            const float leftGain = std::cos(angle);
            const float rightGain = std::sin(angle);

            float outL = filtered * leftGain;
            float outR = filtered * rightGain;

            if (reverbSend > 0.001f && !reverbInL.empty()) {
                reverbInL[f] += outL * reverbSend;
                reverbInR[f] += outR * reverbSend;
            }

            outInterleavedLR[f * 2] += outL;
            outInterleavedLR[f * 2 + 1] += outR;
        }
    }

    // Single-pass stereo cross-coupled Schroeder comb reverb over the master send bus
    if (!reverbInL.empty() && !state.reverbDelayL.empty() && !state.reverbDelayR.empty()) {
        const std::size_t lenL = state.reverbDelayL.size();
        const std::size_t lenR = state.reverbDelayR.size();
        for (std::size_t f = 0; f < frameCount; ++f) {
            const std::size_t idxL = (state.reverbCursor + f) % lenL;
            const std::size_t idxR = (state.reverbCursor + f) % lenR;
            const float wetL = state.reverbDelayL[idxL];
            const float wetR = state.reverbDelayR[idxR];
            state.reverbDelayL[idxL] = reverbInL[f] + wetR * 0.34f;
            state.reverbDelayR[idxR] = reverbInR[f] + wetL * 0.34f;
            outInterleavedLR[f * 2] += wetL;
            outInterleavedLR[f * 2 + 1] += wetR;
        }
        // Keep cursor aligned with LCM(2048, 2560) = 10240 so neither delay line jumps phase
        state.reverbCursor = (state.reverbCursor + frameCount) % 10240u;
    }

    // C1-continuous soft-knee limiter on master stereo bus (no discontinuity at knee)
    constexpr float Knee = 0.85f;
    constexpr float Headroom = 1.0f - Knee;
    for (std::size_t i = 0; i < frameCount * 2; ++i) {
        const float x = outInterleavedLR[i];
        const float absX = std::abs(x);
        if (absX > Knee) {
            const float sign = x >= 0.0f ? 1.0f : -1.0f;
            outInterleavedLR[i] = sign * (Knee + Headroom * std::tanh((absX - Knee) / Headroom));
        }
    }
}

bool ReplayVoice::hasVoiceData() const {
    std::scoped_lock lock(mPlaybackDataMutex);
    return !mPlayChunks.empty();
}

void ReplayVoice::beginExportMix() {
    std::scoped_lock lock(mPlaybackDataMutex);
    mExportMixer.reset();
}

void ReplayVoice::renderExportStereoSlice(
    double fromTick,
    double toTick,
    std::size_t frameCount,
    std::vector<std::int16_t>& outInterleavedPcm16
) {
    outInterleavedPcm16.assign(frameCount * 2, 0);
    if (frameCount == 0 || toTick <= fromTick) return;

    SceneSnapshot sceneCopy;
    {
        std::scoped_lock lock(mSceneMutex);
        sceneCopy = mScene;
        sceneCopy.playing = true;
        sceneCopy.muted = false;
        sceneCopy.exporting = false;
    }

    std::vector<float> mixFloat(frameCount * 2, 0.0f);
    const double ticksPerSample = (toTick - fromTick) / static_cast<double>(frameCount);
    {
        std::scoped_lock dataLock(mPlaybackDataMutex);
        if (mPlayChunks.empty()) return;
        mixStereoBlockLocked(fromTick, ticksPerSample, mixFloat.data(), frameCount, sceneCopy, mExportMixer);
    }

    for (std::size_t i = 0; i < frameCount * 2; ++i) {
        const float clamped = std::clamp(mixFloat[i], -1.0f, 1.0f);
        outInterleavedPcm16[i] = static_cast<std::int16_t>(std::lrint(clamped * 32767.0f));
    }
}

void ReplayVoice::endExportMix() {
    std::scoped_lock lock(mPlaybackDataMutex);
    mExportMixer.reset();
}

bool ReplayVoice::importWavTrack(
    const std::filesystem::path& replayPath,
    const std::filesystem::path& wavPath,
    std::string speakerName,
    std::uint32_t startTick,
    bool spatial3D,
    std::string* error
) {
    const auto fail = [&](std::string msg) {
        if (error) *error = std::move(msg);
        return false;
    };
    if (replayPath.empty() || wavPath.empty()) return fail("Не указан путь к файлу");

    std::ifstream in(wavPath, std::ios::binary);
    if (!in) return fail("Не удалось открыть WAV-файл");

    std::array<char, 12> riff{};
    in.read(riff.data(), 12);
    if (!in || std::memcmp(riff.data(), "RIFF", 4) != 0 || std::memcmp(riff.data() + 8, "WAVE", 4) != 0) {
        return fail("Файл не является корректным WAV");
    }

    std::uint16_t audioFormat = 0;
    std::uint16_t channels = 0;
    std::uint32_t wavSampleRate = 0;
    std::uint16_t bitsPerSample = 0;
    std::vector<std::uint8_t> pcmData;

    while (in) {
        char id[4]{};
        std::uint32_t chunkSize{};
        in.read(id, 4);
        if (!readPod(in, chunkSize)) break;
        if (std::memcmp(id, "fmt ", 4) == 0 && chunkSize >= 16 && chunkSize <= 65536u) {
            std::vector<std::uint8_t> fmt(chunkSize);
            if (!in.read(reinterpret_cast<char*>(fmt.data()), chunkSize)) break;
            audioFormat = readU16LE(fmt.data());
            channels = readU16LE(fmt.data() + 2);
            wavSampleRate = readU32LE(fmt.data() + 4);
            bitsPerSample = readU16LE(fmt.data() + 14);
        } else if (std::memcmp(id, "data", 4) == 0 && chunkSize > 0 && chunkSize <= 128u * 1024u * 1024u) {
            pcmData.resize(chunkSize);
            if (!in.read(reinterpret_cast<char*>(pcmData.data()), chunkSize)) {
                return fail("WAV-файл повреждён или обрезан");
            }
        } else {
            in.seekg(static_cast<std::streamoff>(chunkSize), std::ios::cur);
        }
        if ((chunkSize & 1u) != 0) in.seekg(1, std::ios::cur);
    }

    if ((audioFormat != 1 && audioFormat != 3) || channels == 0 || channels > 2
        || wavSampleRate < 8000 || wavSampleRate > 96000 || pcmData.empty()) {
        return fail("Поддерживаются WAV PCM 16-бит / Float32 (моно/стерео, 8–96 кГц)");
    }

    const std::size_t bytesPerSample = bitsPerSample / 8u;
    if (bytesPerSample == 0 || (audioFormat == 1 && bitsPerSample != 16 && bitsPerSample != 8)
        || (audioFormat == 3 && bitsPerSample != 32)) {
        return fail("Неподдерживаемая разрядность WAV (используйте 16-бит PCM)");
    }

    const std::size_t frameStride = bytesPerSample * channels;
    const std::size_t inputFrames = pcmData.size() / frameStride;
    if (inputFrames == 0) return fail("WAV-файл не содержит аудиоданных");

    std::vector<float> monoIn(inputFrames);
    for (std::size_t i = 0; i < inputFrames; ++i) {
        float sum = 0.0f;
        for (std::uint16_t c = 0; c < channels; ++c) {
            const std::uint8_t* ptr = pcmData.data() + i * frameStride + c * bytesPerSample;
            if (audioFormat == 3 && bitsPerSample == 32) {
                float v = 0.0f;
                std::memcpy(&v, ptr, 4);
                sum += std::isfinite(v) ? std::clamp(v, -1.0f, 1.0f) : 0.0f;
            } else if (bitsPerSample == 16) {
                sum += static_cast<float>(static_cast<std::int16_t>(readU16LE(ptr))) / 32768.0f;
            } else {
                sum += (static_cast<float>(*ptr) - 128.0f) / 128.0f;
            }
        }
        monoIn[i] = sum / static_cast<float>(channels);
    }

    // Resample to 48kHz PCM16
    const double ratio = static_cast<double>(SampleRate) / static_cast<double>(wavSampleRate);
    const std::size_t outCount = std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(inputFrames * ratio)));
    std::vector<std::int16_t> pcm48(outCount);
    for (std::size_t i = 0; i < outCount; ++i) {
        const double pos = static_cast<double>(i) / ratio;
        const std::size_t i0 = std::min(inputFrames - 1, static_cast<std::size_t>(pos));
        const std::size_t i1 = std::min(inputFrames - 1, i0 + 1);
        const float frac = static_cast<float>(pos - static_cast<double>(i0));
        const float s = monoIn[i0] * (1.0f - frac) + monoIn[i1] * frac;
        pcm48[i] = static_cast<std::int16_t>(std::clamp(s * 32767.0f, -32768.0f, 32767.0f));
    }

    // Load existing sidecar (if any), append new track chunks, and atomically write back
    const auto vpath = voiceReplayPath(replayPath);
    std::vector<SpeakerRecord> speakers;
    std::vector<VoiceChunk> chunks;
    readVoiceFile(vpath, speakers, chunks);

    if (speakerName.empty()) speakerName = "VoiceTrack";
    const std::string norm = normalizePlayerName(speakerName);
    const std::string key = norm.empty() ? "voicetrack" : norm;
    std::uint16_t speakerId = 0;
    bool foundSpeaker = false;
    for (const auto& sp : speakers) {
        if (sp.normalizedName == key) {
            speakerId = sp.id;
            foundSpeaker = true;
            break;
        }
    }
    if (!foundSpeaker) {
        if (speakers.size() >= MaxSpeakers) return fail("Превышен лимит дорожек голоса");
        speakerId = static_cast<std::uint16_t>(speakers.size());
        SpeakerRecord rec;
        rec.id = speakerId;
        rec.name = speakerName;
        rec.normalizedName = key;
        rec.spatial3D = spatial3D;
        rec.defaultRange = mProximityRange.load(std::memory_order_acquire);
        speakers.push_back(std::move(rec));
    }

    std::size_t offset = 0;
    while (offset < pcm48.size() && chunks.size() < MaxChunks) {
        const std::size_t take = std::min<std::size_t>(ChunkFrameSize, pcm48.size() - offset);
        const std::uint64_t ms = (offset * 1000ull) / SampleRate;
        VoiceChunk ch;
        ch.startTick = startTick + static_cast<std::uint32_t>(ms / 50ull);
        ch.subTickMs = static_cast<std::uint16_t>(ms % 50ull);
        ch.speakerId = speakerId;
        ch.flags = (spatial3D ? ChunkFlagSpatial3D : ChunkFlagAmbient2D) | ChunkFlagImaAdpcm;
        ch.fxId = 0;
        ch.sampleCount = static_cast<std::uint32_t>(take);
        ch.payload = encodeImaAdpcm(pcm48.data() + offset, take);
        chunks.push_back(std::move(ch));
        offset += take;
    }

    std::sort(chunks.begin(), chunks.end(), [](const VoiceChunk& a, const VoiceChunk& b) {
        if (a.startTick != b.startTick) return a.startTick < b.startTick;
        return a.subTickMs < b.subTickMs;
    });

    auto tmp = vpath;
    tmp += ".tmp";
    if (!writeVoiceFile(tmp, speakers, chunks)) {
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        return fail("Не удалось сохранить файл голоса .replayvoice");
    }
    std::error_code ec;
    std::filesystem::rename(tmp, vpath, ec);
    if (ec) {
        ec.clear();
        std::filesystem::remove(vpath, ec);
        ec.clear();
        std::filesystem::rename(tmp, vpath, ec);
    }
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return fail("Не удалось заменить файл .replayvoice");
    }

    // Hot-reload if this replay is currently open in playback
    bool isCurrent = false;
    {
        std::scoped_lock lock(mPlaybackDataMutex);
        isCurrent = (mPlaybackReplayPath == replayPath);
        if (isCurrent) {
            mPlaySpeakers = std::move(speakers);
            mPlayChunks = std::move(chunks);
        }
    }
    if (isCurrent) {
        std::scoped_lock lock(mSceneMutex);
        if (!mAudioOutput->stream) startAudioOutputLocked();
    }
    return true;
}

void ReplayVoice::setMasterVolume(float volume) {
    mMasterVolume.store(std::clamp(volume, 0.0f, 2.0f), std::memory_order_release);
}

float ReplayVoice::masterVolume() const noexcept {
    return mMasterVolume.load(std::memory_order_acquire);
}

void ReplayVoice::setProximityRange(float blocks) {
    mProximityRange.store(std::clamp(blocks, 8.0f, 128.0f), std::memory_order_release);
}

float ReplayVoice::proximityRange() const noexcept {
    return mProximityRange.load(std::memory_order_acquire);
}

void ReplayVoice::setWallAcoustics(bool enabled) {
    mWallAcoustics.store(enabled, std::memory_order_release);
}

bool ReplayVoice::wallAcoustics() const noexcept {
    return mWallAcoustics.load(std::memory_order_acquire);
}

std::vector<ReplayVoice::SpeakerSummary> ReplayVoice::loadedSpeakers() const {
    std::scoped_lock lock(mPlaybackDataMutex);
    std::vector<SpeakerSummary> out;
    out.reserve(mPlaySpeakers.size());
    for (const auto& sp : mPlaySpeakers) {
        SpeakerSummary s;
        s.id = sp.id;
        s.name = sp.name;
        s.spatial3D = sp.spatial3D;
        s.rangeBlocks = sp.defaultRange;
        out.push_back(std::move(s));
    }
    for (const auto& ch : mPlayChunks) {
        if (ch.speakerId < out.size()) {
            ++out[ch.speakerId].chunkCount;
            out[ch.speakerId].durationSeconds += static_cast<double>(ch.sampleCount) / static_cast<double>(SampleRate);
        }
    }
    return out;
}

std::size_t ReplayVoice::loadedChunkCount() const {
    std::scoped_lock lock(mPlaybackDataMutex);
    return mPlayChunks.size();
}

ReplayVoice::BridgeStatus ReplayVoice::bridgeStatus() const {
    BridgeStatus status;
    status.running = mBridgeRunning.load(std::memory_order_acquire);
    {
        std::scoped_lock lock(mConfigMutex);
        status.port = mBridgePort;
    }
    status.packetsReceived = mPacketsReceived.load(std::memory_order_relaxed);
    status.chunksRecorded = mChunksRecorded.load(std::memory_order_relaxed);
    const auto lastMs = mLastPacketTimeMs.load(std::memory_order_acquire);
    const auto now = monotonicNowMs();
    status.recentlyActive = (lastMs != 0 && now >= lastMs && (now - lastMs) <= 4000);
    {
        std::scoped_lock lock(mBridgeInfoMutex);
        status.lastSpeaker = mLastSpeakerName;
    }
    return status;
}

} // namespace bedrocktools::replay
