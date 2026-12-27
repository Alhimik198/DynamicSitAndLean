#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace DynamicSitAndLean
{
    // Is there an object where the body, the hands or the seat would be?
    //
    // Everything here is pure arithmetic in the marker's own frame, so it can be
    // unit-tested without a game. The axes are the ones the live report used:
    //   fwd  - outward from the marker along its yaw (where the actor faces away
    //          from a wall, or over a railing)
    //   side - across it, positive to the left
    //   z    - up from the marker's own position
    //
    // Objects are taken as boxes, not as points. A centre test was the old rule and
    // it let a wheel of cheese 39 units out block nothing while a goblet 21 units
    // out blocked a spot: the wheel is wide and the goblet is not.
    namespace Clearance
    {
        // Which part of the pose an object is in the way of. Reported as-is, so the
        // names are the ones a person reads in the editor.
        enum class Zone : std::uint8_t
        {
            kNone = 0,
            kBody,  // where the person stands or sits
            kHands, // the surface under the hands of a leaning pose
            kSeat,  // the seat surface itself
            kFeet   // the floor in front of a seat
        };

        [[nodiscard]] constexpr std::string_view ZoneName(Zone z) noexcept
        {
            switch (z) {
            case Zone::kBody:  return "body";
            case Zone::kHands: return "hands";
            case Zone::kSeat:  return "seat";
            case Zone::kFeet:  return "feet";
            default:           return "none";
            }
        }

        // A box in the marker's frame, axis-aligned to it.
        struct Volume
        {
            float fwdMin{ 0.0f };
            float fwdMax{ 0.0f };
            float sideHalf{ 0.0f };
            float zMin{ 0.0f };
            float zMax{ 0.0f };
            Zone  zone{ Zone::kNone };
        };

        // An object, already brought into the marker's frame. yaw is its rotation
        // relative to the marker, so a crate standing askew is not over-measured.
        struct Obstacle
        {
            float fwd{ 0.0f };
            float side{ 0.0f };
            float halfFwd{ 0.0f };  // half extent along its own x before rotation
            float halfSide{ 0.0f };
            float yaw{ 0.0f };      // radians, object yaw minus marker yaw
            float zMin{ 0.0f };
            float zMax{ 0.0f };
        };

        // Anything whose top is below this is floor, a rug or a flagstone: it is
        // what the pose stands on, not something in its way.
        inline constexpr float kFloorTopZ = 5.0f;

        // A reference whose box is larger than this in any horizontal direction is a
        // building, a rock face or a room-sized activator, not an object on a
        // surface. Those are the business of the hazard and navmesh tests.
        inline constexpr float kMaxObjectExtent = 300.0f;

        // Do two yaw-rotated rectangles overlap? Separating-axis test over the four
        // face normals, which is exact for boxes that differ only in yaw.
        [[nodiscard]] bool RectsOverlap(
            float aFwd, float aSide, float aHalfFwd, float aHalfSide, float aYaw,
            float bFwd, float bSide, float bHalfFwd, float bHalfSide, float bYaw) noexcept;

        [[nodiscard]] bool Overlaps(const Volume& v, const Obstacle& o) noexcept;

        // The volumes a pose of this kind needs free. topZ is the height of the
        // surface under the hands or the seat, measured from the marker's position;
        // it is passed in because a preset's stored surface point can be off by
        // twenty units and only a ray knows the truth.
        [[nodiscard]] std::vector<Volume> VolumesForSit(float topZ);
        [[nodiscard]] std::vector<Volume> VolumesForWallLean();
        [[nodiscard]] std::vector<Volume> VolumesForRailLean(float topZ);

        // Where to look for the surface a marker rests on. The first try probed a
        // fixed 12 units out from the marker, which happened to fit one preset in a
        // tavern and missed every automatic railing: those record their surface 36
        // units out. So the probe goes to the surface point the marker itself
        // recorded, with a small ring around it, because a railing is thin.
        struct ProbePoint
        {
            float x{ 0.0f };
            float y{ 0.0f };
        };

        [[nodiscard]] std::vector<ProbePoint> SurfaceProbePoints(
            float markerX, float markerY, float markerYaw,
            float surfaceX, float surfaceY);

        // Brings a world-space box into the marker's frame.
        void ToMarkerFrame(
            float markerX, float markerY, float markerZ, float markerYaw,
            float objX, float objY, float objZ,
            float objHalfX, float objHalfY, float objHalfZ, float objYaw,
            Obstacle& out) noexcept;
    }
}
