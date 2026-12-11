#pragma once

#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/Types.hpp>
#include <bedrocktools/sdk/input/MoveInput.hpp>
#include <bedrocktools/sdk/world/Dimension.hpp>
#include <bedrocktools/sdk/world/Level.hpp>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace bedrocktools::sdk {

class Actor {
public:
    static inline std::atomic<std::ptrdiff_t> sLayoutDelta{0};
    static inline std::atomic<bool> sLayoutCalibrated{false};

    static bool calibrateFromLiveLevel(const Actor* sampleActor, const void* liveLevel) {
        if (!sampleActor || !liveLevel) return false;
        const auto base = reinterpret_cast<std::uintptr_t>(sampleActor);
        for (std::size_t off = 0x100; off <= 0x480; off += sizeof(void*)) {
            const void* candidate = *reinterpret_cast<const void* const*>(base + off);
            if (candidate == liveLevel) {
                sLayoutDelta.store(
                    static_cast<std::ptrdiff_t>(off) - static_cast<std::ptrdiff_t>(offsets::Actor::mLevel),
                    std::memory_order_release
                );
                sLayoutCalibrated.store(true, std::memory_order_release);
                return true;
            }
        }
        return false;
    }

    static std::size_t shifted(std::size_t offset) {
        const auto d = sLayoutDelta.load(std::memory_order_acquire);
        const auto v = static_cast<std::ptrdiff_t>(offset) + d;
        return v > 0 ? static_cast<std::size_t>(v) : offset;
    }

    void* entityContext() {
        return reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(this) + offsets::Actor::mEntityContext);
    }

    static bool isPlausiblePointer(const void* ptr) {
        const auto raw = reinterpret_cast<std::uintptr_t>(ptr);
        const auto untagged = raw & 0x00FFFFFFFFFFFFFFULL;
        return untagged >= 0x10000000ULL && untagged < 0x0001000000000000ULL && (untagged & 7ULL) == 0;
    }

    bool hasValidEntityContext() const {
        const auto base = reinterpret_cast<std::uintptr_t>(this) + offsets::Actor::mEntityContext;
        const void* reg = *reinterpret_cast<const void* const*>(base);
        const void* enttReg = *reinterpret_cast<const void* const*>(base + sizeof(void*));
        return isPlausiblePointer(reg) && isPlausiblePointer(enttReg);
    }

    void* stateVectorComponent() const {
        if (hasValidEntityContext()) {
            auto* ctx = reinterpret_cast<EntityContext*>(const_cast<Actor*>(this)->entityContext());
            if (auto* comp = ctx->tryGetComponent<::StateVectorComponent>()) return comp;
        }
        auto* p = field<void*>(this, shifted(offsets::Actor::mStateVectorComponent));
        return isPlausiblePointer(p) ? p : nullptr;
    }
    void* rotationComponent() const {
        if (hasValidEntityContext()) {
            auto* ctx = reinterpret_cast<EntityContext*>(const_cast<Actor*>(this)->entityContext());
            if (auto* comp = ctx->tryGetComponent<::ActorRotationComponent>()) return comp;
        }
        auto* p = field<void*>(this, shifted(offsets::Actor::mActorRotationComponent));
        return isPlausiblePointer(p) ? p : nullptr;
    }
    void* aabbShapeComponent() const {
        if (hasValidEntityContext()) {
            auto* ctx = reinterpret_cast<EntityContext*>(const_cast<Actor*>(this)->entityContext());
            if (auto* comp = ctx->tryGetComponent<::AABBShapeComponent>()) return comp;
        }
        auto* p = field<void*>(this, shifted(offsets::Actor::mStateVectorComponent) + offsets::BuiltInActorComponents::mAABBShapeComponent);
        return isPlausiblePointer(p) ? p : nullptr;
    }
    Level* level() const {
        auto* p = field<Level*>(this, shifted(offsets::Actor::mLevel));
        return isPlausiblePointer(p) ? p : nullptr;
    }
    Dimension* dimension() const {
        auto* p = field<Dimension*>(this, shifted(offsets::Actor::mDimension));
        return isPlausiblePointer(p) ? p : nullptr;
    }
    int hurtTime() const { return field<int>(this, offsets::Actor::mHurtTime); }
    std::uint32_t categories() const { return field<std::uint32_t>(this, shifted(offsets::Actor::mCategories)); }

    Vec3 position() const {
        auto* component = stateVectorComponent();
        return component ? field<Vec3>(component, 0) : Vec3{};
    }

    Vec2 rotation() const {
        auto* component = rotationComponent();
        return component ? field<Vec2>(component, 0) : Vec2{};
    }

    AABB bounds() const {
        auto* component = aabbShapeComponent();
        if (!component) return {};
        return field<AABB>(component, offsets::AABBShapeComponent::mAABB);
    }

    bool hasCategory(std::uint32_t category) const { return (categories() & category) != 0; }
};

class Player : public Actor {
public:
    std::string& name() { return field<std::string>(this, offsets::Player::mName); }
    const std::string& name() const { return field<std::string>(this, offsets::Player::mName); }
    void* skin() const { return field<void*>(this, offsets::Player::mSkin); }
};

}
