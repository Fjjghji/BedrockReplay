#pragma once

#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/Types.hpp>
#include <bedrocktools/sdk/world/Dimension.hpp>
#include <bedrocktools/sdk/world/Level.hpp>
#include <cstdint>
#include <string>

namespace bedrocktools::sdk {

class Actor {
public:
    void* entityContext() {
        return reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(this) + offsets::Actor::mEntityContext);
    }

    static bool isPlausiblePointer(const void* ptr) {
        const auto raw = reinterpret_cast<std::uintptr_t>(ptr);
        const auto untagged = raw & 0x00FFFFFFFFFFFFFFULL;
        return untagged >= 0x10000000ULL && untagged < 0x0001000000000000ULL && (untagged & 7ULL) == 0;
    }

    void* stateVectorComponent() const {
        auto* p = field<void*>(this, offsets::Actor::mStateVectorComponent);
        return isPlausiblePointer(p) ? p : nullptr;
    }
    void* rotationComponent() const {
        auto* p = field<void*>(this, offsets::Actor::mActorRotationComponent);
        return isPlausiblePointer(p) ? p : nullptr;
    }
    Level* level() const {
        auto* p = field<Level*>(this, offsets::Actor::mLevel);
        return isPlausiblePointer(p) ? p : nullptr;
    }
    Dimension* dimension() const {
        auto* p = field<Dimension*>(this, offsets::Actor::mDimension);
        return isPlausiblePointer(p) ? p : nullptr;
    }
    int hurtTime() const { return field<int>(this, offsets::Actor::mHurtTime); }
    std::uint32_t categories() const { return field<std::uint32_t>(this, offsets::Actor::mCategories); }

    Vec3 position() const {
        auto* component = stateVectorComponent();
        return component ? field<Vec3>(component, 0) : Vec3{};
    }

    Vec2 rotation() const {
        auto* component = rotationComponent();
        return component ? field<Vec2>(component, 0) : Vec2{};
    }

    AABB bounds() const {
        auto* component = field<void*>(this, offsets::Actor::mStateVectorComponent + offsets::BuiltInActorComponents::mAABBShapeComponent);
        if (!isPlausiblePointer(component)) return {};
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
