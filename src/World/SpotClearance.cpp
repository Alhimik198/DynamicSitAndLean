#include "World/SpotClearance.h"

#include <algorithm>
#include <cmath>

namespace DynamicSitAndLean::Clearance
{
    namespace
    {
        // Half-width of a rectangle when measured along an arbitrary axis.
        float ProjectedRadius(float halfFwd, float halfSide, float yaw, float axX, float axY) noexcept
        {
            const float c = std::cos(yaw);
            const float s = std::sin(yaw);
            // The box's own axes in the frame we are testing in.
            const float ux = c, uy = s;        // along halfFwd
            const float vx = -s, vy = c;       // along halfSide
            return halfFwd * std::fabs(ux * axX + uy * axY) +
                   halfSide * std::fabs(vx * axX + vy * axY);
        }

        bool SeparatedOn(float axX, float axY,
                         float aFwd, float aSide, float aHalfFwd, float aHalfSide, float aYaw,
                         float bFwd, float bSide, float bHalfFwd, float bHalfSide, float bYaw) noexcept
        {
            const float dFwd = bFwd - aFwd;
            const float dSide = bSide - aSide;
            const float centreGap = std::fabs(dFwd * axX + dSide * axY);
            const float reach = ProjectedRadius(aHalfFwd, aHalfSide, aYaw, axX, axY) +
                                ProjectedRadius(bHalfFwd, bHalfSide, bYaw, axX, axY);
            return centreGap > reach;
        }
    }

    bool RectsOverlap(
        float aFwd, float aSide, float aHalfFwd, float aHalfSide, float aYaw,
        float bFwd, float bSide, float bHalfFwd, float bHalfSide, float bYaw) noexcept
    {
        // Four candidate separating axes: the face normals of both rectangles. For
        // boxes that differ only in yaw these are sufficient, so a single axis with
        // a gap proves they do not touch.
        const float ca = std::cos(aYaw), sa = std::sin(aYaw);
        const float cb = std::cos(bYaw), sb = std::sin(bYaw);
        const float axes[4][2] = { { ca, sa }, { -sa, ca }, { cb, sb }, { -sb, cb } };
        for (const auto& ax : axes) {
            if (SeparatedOn(ax[0], ax[1],
                            aFwd, aSide, aHalfFwd, aHalfSide, aYaw,
                            bFwd, bSide, bHalfFwd, bHalfSide, bYaw)) {
                return false;
            }
        }
        return true;
    }

    bool Overlaps(const Volume& v, const Obstacle& o) noexcept
    {
        // Floor, rugs and flagstones are what the pose rests on.
        if (o.zMax <= kFloorTopZ) {
            return false;
        }
        if (o.zMax <= v.zMin || o.zMin >= v.zMax) {
            return false;
        }
        const float vFwd = (v.fwdMin + v.fwdMax) * 0.5f;
        const float vHalfFwd = (v.fwdMax - v.fwdMin) * 0.5f;
        if (vHalfFwd <= 0.0f || v.sideHalf <= 0.0f) {
            return false;
        }
        return RectsOverlap(vFwd, 0.0f, vHalfFwd, v.sideHalf, 0.0f,
                            o.fwd, o.side, o.halfFwd, o.halfSide, o.yaw);
    }

    std::vector<Volume> VolumesForSit(float topZ)
    {
        // On the seat, and the floor where the feet go. The upper limit is 60 above
        // the seat, not 25: a tall object standing on a stool was missed by the
        // shorter box.
        return {
            Volume{ -22.0f, 22.0f, 22.0f, topZ - 6.0f, topZ + 60.0f, Zone::kSeat },
            Volume{ 0.0f, 40.0f, 20.0f, kFloorTopZ, 40.0f, Zone::kFeet }
        };
    }

    std::vector<Volume> VolumesForWallLean()
    {
        // Just the body: back to the wall, so the volume reaches outward.
        return { Volume{ -8.0f, 35.0f, 20.0f, kFloorTopZ, 110.0f, Zone::kBody } };
    }

    std::vector<Volume> VolumesForRailLean(float topZ)
    {
        // The body stands behind the railing, and the hands rest on top of it, so
        // the surface itself has to be clear as well - that is where the bottles and
        // the cheese sat in the tavern.
        return {
            Volume{ -8.0f, 35.0f, 20.0f, kFloorTopZ, 110.0f, Zone::kBody },
            Volume{ -25.0f, 2.0f, 32.0f, topZ - 4.0f, topZ + 30.0f, Zone::kHands }
        };
    }

    std::vector<ProbePoint> SurfaceProbePoints(
        float markerX, float markerY, float markerYaw,
        float surfaceX, float surfaceY)
    {
        const float fx = std::sin(markerYaw);
        const float fy = std::cos(markerYaw);
        const float sx = -fy;  // sideways
        const float sy = fx;

        // How far out the marker says its surface is. If it recorded nothing usable
        // we fall back to a short step outward rather than probing the marker's own
        // feet, where the floor is.
        const float dx = surfaceX - markerX;
        const float dy = surfaceY - markerY;
        const float out = dx * fx + dy * fy;
        const float cx = (std::fabs(out) > 1.0f) ? surfaceX : markerX + fx * 18.0f;
        const float cy = (std::fabs(out) > 1.0f) ? surfaceY : markerY + fy * 18.0f;

        std::vector<ProbePoint> pts;
        pts.reserve(5);
        pts.push_back({ cx, cy });
        // A railing is thin, so a single ray through it is easy to miss.
        for (const float d : { -6.0f, 6.0f }) {
            pts.push_back({ cx + fx * d, cy + fy * d });
            pts.push_back({ cx + sx * d, cy + sy * d });
        }
        return pts;
    }

    void ToMarkerFrame(
        float markerX, float markerY, float markerZ, float markerYaw,
        float objX, float objY, float objZ,
        float objHalfX, float objHalfY, float objHalfZ, float objYaw,
        Obstacle& out) noexcept
    {
        // Skyrim's yaw is clockwise from +Y, so forward is (sin, cos).
        const float fx = std::sin(markerYaw);
        const float fy = std::cos(markerYaw);
        const float dx = objX - markerX;
        const float dy = objY - markerY;
        out.fwd = dx * fx + dy * fy;
        out.side = -dx * fy + dy * fx;
        // An object's own +Y is its forward, the same convention as the marker's,
        // so its Y extent is the one that lines up with fwd at zero relative yaw.
        out.halfFwd = objHalfY;
        out.halfSide = objHalfX;
        out.yaw = objYaw - markerYaw;
        out.zMin = objZ - markerZ - objHalfZ;
        out.zMax = objZ - markerZ + objHalfZ;
    }
}
