#pragma once
#include <optional>
#include <string_view>

namespace GraphicsTweaks {
struct ConditionalVisibility {
    bool fakeGlow, smoke, burnMarks;
    bool operator==(const ConditionalVisibility&) const = default;

    std::optional<bool> ForObject(std::string_view name) const {
        if (name == "FakeGlow0" || name == "FakeGlow1" || name == "ObstacleFakeGlow") return fakeGlow;
        if (name == "BigSmokePS") return smoke;
        if (name == "SaberBurnMarksArea") return burnMarks;
        return std::nullopt;
    }

    static ConditionalVisibility Current();
    void RefreshChanges() const;
};
}
