#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

#ifndef DSL_UNIT_TEST
#include <RE/N/NiPoint3.h>
#endif

namespace DynamicSitAndLean::Math
{
    inline constexpr float kEps = 1e-5f;
    inline constexpr float kPi = std::numbers::pi_v<float>;
    inline constexpr float kTwoPi = 2.0f * std::numbers::pi_v<float>;
    inline constexpr float kDegToRad = kPi / 180.0f;
    inline constexpr float kRadToDeg = 180.0f / kPi;
    inline constexpr float kVanillaSitMarkerOffsetZ = 34.0f;  // verified from ChairInvisibleSingle.nif BSFurnitureMarkerNode

    struct Vec3
    {
        float x{ 0.0f };
        float y{ 0.0f };
        float z{ 0.0f };

        constexpr Vec3 operator+(const Vec3& rhs) const noexcept { return { x + rhs.x, y + rhs.y, z + rhs.z }; }
        constexpr Vec3 operator-(const Vec3& rhs) const noexcept { return { x - rhs.x, y - rhs.y, z - rhs.z }; }
        constexpr Vec3 operator*(float s) const noexcept { return { x * s, y * s, z * s }; }
        constexpr Vec3 operator-() const noexcept { return { -x, -y, -z }; }
    };

#ifndef DSL_UNIT_TEST
    inline Vec3 ToVec3(const RE::NiPoint3& p) noexcept { return { p.x, p.y, p.z }; }
    inline RE::NiPoint3 ToNi(const Vec3& v) noexcept { return { v.x, v.y, v.z }; }
#endif

    inline bool IsFinite(const Vec3& v) noexcept
    {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    inline constexpr float Dot(const Vec3& a, const Vec3& b) noexcept
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    inline constexpr Vec3 Cross(const Vec3& a, const Vec3& b) noexcept
    {
        return {
            a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x
        };
    }

    inline constexpr float LengthSq(const Vec3& v) noexcept
    {
        return Dot(v, v);
    }

    inline float Length(const Vec3& v) noexcept
    {
        return std::sqrt(LengthSq(v));
    }

    inline float Dist2D(const Vec3& a, const Vec3& b) noexcept
    {
        const float dx = a.x - b.x;
        const float dy = a.y - b.y;
        return std::sqrt(dx * dx + dy * dy);
    }

    inline float Dist2DSq(const Vec3& a, const Vec3& b) noexcept
    {
        const float dx = a.x - b.x;
        const float dy = a.y - b.y;
        return dx * dx + dy * dy;
    }

    // Uniform-grid bucketing, shared by the scanner's tile grid and the marker
    // spacing index. Kept here as plain float math so the completeness invariant
    // below can be unit-tested without any game types.
    [[nodiscard]] inline std::int32_t GridIndex(float v, float cellSize) noexcept
    {
        return static_cast<std::int32_t>(std::floor(v / cellSize));
    }

    // How many rings around a query point's own cell must be visited so that every
    // point within `radius` of it is certain to fall inside the visited block.
    // Guarantee: |GridIndex(a) - GridIndex(b)| <= GridRingFor(radius, size) for any
    // a, b no more than `radius` apart along one axis.
    [[nodiscard]] inline int GridRingFor(float radius, float cellSize) noexcept
    {
        return (cellSize > 0.0f) ? static_cast<int>(std::ceil(radius / cellSize)) : 0;
    }

    inline float Dist3D(const Vec3& a, const Vec3& b) noexcept
    {
        return Length(a - b);
    }

    inline float Dist3DSq(const Vec3& a, const Vec3& b) noexcept
    {
        return LengthSq(a - b);
    }

    inline Vec3 SafeNormalize(const Vec3& v, const Vec3& fallback = { 0.0f, 1.0f, 0.0f }) noexcept
    {
        const float lenSq = LengthSq(v);
        if (!std::isfinite(lenSq) || lenSq <= kEps * kEps) {
            return fallback;
        }
        const float inv = 1.0f / std::sqrt(lenSq);
        return v * inv;
    }

    inline float AngleDegBetween(const Vec3& a, const Vec3& b) noexcept
    {
        const Vec3 na = SafeNormalize(a, { 0.0f, 0.0f, 1.0f });
        const Vec3 nb = SafeNormalize(b, { 0.0f, 0.0f, 1.0f });
        const float d = std::clamp(Dot(na, nb), -1.0f, 1.0f);
        return std::acos(d) * kRadToDeg;
    }

    // Skyrim yaw convention: forward = (sin(yaw), cos(yaw), 0)
    inline float HeadingYawFromDir(float dx, float dy) noexcept
    {
        if (!std::isfinite(dx) || !std::isfinite(dy) || (dx * dx + dy * dy) <= kEps * kEps) {
            return 0.0f;
        }
        return std::atan2(dx, dy);
    }

    inline Vec3 ForwardFromYaw(float yaw) noexcept
    {
        return { std::sin(yaw), std::cos(yaw), 0.0f };
    }

    inline float SitMarkerZ(float topZ, float seatZOffset) noexcept
    {
        return topZ - kVanillaSitMarkerOffsetZ + seatZOffset;
    }

    inline float SitSeatZFromMarkerZ(float markerZ) noexcept
    {
        return markerZ + kVanillaSitMarkerOffsetZ;
    }

    inline float ClampAngleDeg(float deg, float minDeg, float maxDeg) noexcept
    {
        return std::clamp(deg, minDeg, maxDeg);
    }

    inline constexpr float kExteriorCellSize = 4096.0f;

    inline bool DoesRangeOverlapExteriorCell(
        float px,
        float py,
        float radius,
        std::int32_t cellX,
        std::int32_t cellY,
        float cellSize = kExteriorCellSize) noexcept
    {
        const float minX = static_cast<float>(cellX) * cellSize;
        const float maxX = minX + cellSize;
        const float minY = static_cast<float>(cellY) * cellSize;
        const float maxY = minY + cellSize;
        return (px + radius >= minX) && (px - radius <= maxX) &&
               (py + radius >= minY) && (py - radius <= maxY);
    }

    inline Vec3 ClosestPointOnSegment2D(float px, float py, const Vec3& p0, const Vec3& p1) noexcept
    {
        const float dx = p1.x - p0.x;
        const float dy = p1.y - p0.y;
        const float lenSq = dx * dx + dy * dy;
        if (lenSq <= kEps * kEps) {
            return p0;
        }
        const float t = std::clamp(((px - p0.x) * dx + (py - p0.y) * dy) / lenSq, 0.0f, 1.0f);
        return { p0.x + dx * t, p0.y + dy * t, p0.z + (p1.z - p0.z) * t };
    }

    inline Vec3 ClosestPointOnTriangle2D(
        float px,
        float py,
        const Vec3& a,
        const Vec3& b,
        const Vec3& c) noexcept
    {
        const float abx = b.x - a.x;
        const float aby = b.y - a.y;
        const float acx = c.x - a.x;
        const float acy = c.y - a.y;
        const float apx = px - a.x;
        const float apy = py - a.y;
        const float det = abx * acy - aby * acx;
        if (std::fabs(det) > kEps) {
            const float invDet = 1.0f / det;
            const float u = (apx * acy - apy * acx) * invDet;
            const float v = (abx * apy - aby * apx) * invDet;
            const float w = 1.0f - u - v;
            if (u >= 0.0f && v >= 0.0f && w >= 0.0f) {
                return { px, py, w * a.z + u * b.z + v * c.z };
            }
        }
        const Vec3 q0 = ClosestPointOnSegment2D(px, py, a, b);
        const Vec3 q1 = ClosestPointOnSegment2D(px, py, b, c);
        const Vec3 q2 = ClosestPointOnSegment2D(px, py, c, a);
        const float d0 = (q0.x - px) * (q0.x - px) + (q0.y - py) * (q0.y - py);
        const float d1 = (q1.x - px) * (q1.x - px) + (q1.y - py) * (q1.y - py);
        const float d2 = (q2.x - px) * (q2.x - px) + (q2.y - py) * (q2.y - py);
        if (d0 <= d1 && d0 <= d2) {
            return q0;
        }
        return (d1 <= d2) ? q1 : q2;
    }
}
