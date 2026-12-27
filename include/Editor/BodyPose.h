#pragma once

#include "Core/Settings.h"

namespace DynamicSitAndLean::Editor
{
    // A marker used to be drawn as a wireframe box, which told the user nothing
    // about the pose and was a pinpoint to click. Instead we draw a human
    // silhouette in the marker's own facing plane, so the shape itself says
    // "sitting" / "leaning on a wall" / "leaning on a rail", and the picker
    // tests the whole body instead of one projected point.
    //
    // Coordinates are local and two-dimensional: f runs along the marker's
    // facing direction, z is height above floorZ. Skyrim units.
    struct Joint
    {
        float f{ 0.0f };
        float z{ 0.0f };
    };

    struct Limb
    {
        Joint a{};
        Joint b{};
        float halfWidth{ 4.0f };
    };

    struct BodyPose
    {
        Limb  limbs[6]{};
        int   limbCount{ 0 };
        Joint head{};
        float headR{ 9.0f };
    };

    // seatH is the seat height above floorZ; it is ignored for the lean poses.
    [[nodiscard]] inline BodyPose MakeBodyPose(MarkerKind kind, float seatH) noexcept
    {
        BodyPose p{};
        switch (kind) {
        case MarkerKind::kSit: {
            // Seated side profile: thigh forward from the seat, shin down to the
            // floor, torso up from the pelvis, forearm resting on the thigh.
            const float s = (seatH > 8.0f) ? seatH : 34.0f;
            p.limbs[0] = { { 0.0f, s }, { 20.0f, s + 1.0f }, 7.0f };          // thigh
            p.limbs[1] = { { 20.0f, s + 1.0f }, { 22.0f, 0.0f }, 5.0f };      // shin
            p.limbs[2] = { { 22.0f, 0.0f }, { 30.0f, 0.0f }, 4.0f };          // foot
            p.limbs[3] = { { 0.0f, s }, { -2.0f, s + 40.0f }, 11.0f };        // torso
            p.limbs[4] = { { -2.0f, s + 36.0f }, { 8.0f, s + 20.0f }, 4.5f }; // upper arm
            p.limbs[5] = { { 8.0f, s + 20.0f }, { 18.0f, s + 8.0f }, 4.0f };  // forearm
            p.limbCount = 6;
            p.head = { -3.0f, s + 52.0f };
            p.headR = 8.5f;
            break;
        }
        case MarkerKind::kWallLean:
            // Standing with the back against the wall behind (-f), feet forward.
            p.limbs[0] = { { 12.0f, 0.0f }, { 7.0f, 34.0f }, 5.5f };     // shin
            p.limbs[1] = { { 7.0f, 34.0f }, { 0.0f, 62.0f }, 7.0f };     // thigh
            p.limbs[2] = { { 0.0f, 62.0f }, { -6.0f, 108.0f }, 11.0f };  // torso
            p.limbs[3] = { { -5.0f, 100.0f }, { -1.0f, 82.0f }, 4.5f };  // upper arm
            p.limbs[4] = { { -1.0f, 82.0f }, { 4.0f, 66.0f }, 4.0f };    // forearm
            p.limbs[5] = { { 12.0f, 0.0f }, { 20.0f, 0.0f }, 4.0f };     // foot
            p.limbCount = 6;
            p.head = { -8.0f, 121.0f };
            break;

        case MarkerKind::kRailLean:
            // Leaning forward onto the rail, which sits behind the marker (-f),
            // with the forearms resting on it.
            p.limbs[0] = { { 14.0f, 0.0f }, { 9.0f, 34.0f }, 5.5f };     // shin
            p.limbs[1] = { { 9.0f, 34.0f }, { 4.0f, 62.0f }, 7.0f };     // thigh
            p.limbs[2] = { { 4.0f, 62.0f }, { -4.0f, 104.0f }, 11.0f };  // torso
            p.limbs[3] = { { -4.0f, 100.0f }, { -14.0f, 90.0f }, 4.5f }; // upper arm
            p.limbs[4] = { { -14.0f, 90.0f }, { -26.0f, 87.0f }, 4.0f }; // forearm on rail
            p.limbs[5] = { { 14.0f, 0.0f }, { 22.0f, 0.0f }, 4.0f };     // foot
            p.limbCount = 6;
            p.head = { -9.0f, 116.0f };
            break;
        }
        return p;
    }
}
