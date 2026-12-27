#include "PCH.h"
#include "Editor/EditorGizmo.h"

#include "Core/MathUtils.h"
#include "World/PresetStore.h"

namespace DynamicSitAndLean::Editor
{
    namespace
    {
        constexpr float kAxisHitRadiusPx = 12.0f;
        constexpr float kRingHitRadiusPx = 12.0f;
        constexpr float kCenterHitRadiusPx = 13.0f;

        bool ProjectPoint(
            RE::NiCamera* cam,
            const RE::NiPoint3& pt,
            float vw,
            float vh,
            ImVec2& out)
        {
            if (!cam || vw <= 1.0f || vh <= 1.0f) {
                return false;
            }
            float sx = 0.0f, sy = 0.0f, sz = 0.0f;
            if (!RE::NiCamera::WorldPtToScreenPt3(
                    cam->GetRuntimeData().worldToCam,
                    cam->GetRuntimeData2().port,
                    pt, sx, sy, sz, 1e-5f) ||
                sz <= 0.0f || sz > 1.0f) {
                return false;
            }
            out = ImVec2(sx * vw, (1.0f - sy) * vh);
            return true;
        }

        float Dist2D(const ImVec2& a, const ImVec2& b) noexcept
        {
            return std::hypotf(a.x - b.x, a.y - b.y);
        }

        float DistPointToSegment(const ImVec2& p, const ImVec2& a, const ImVec2& b) noexcept
        {
            const float dx = b.x - a.x;
            const float dy = b.y - a.y;
            const float lenSq = dx * dx + dy * dy;
            if (lenSq < 1e-4f) {
                return Dist2D(p, a);
            }
            const float t = std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / lenSq, 0.0f, 1.0f);
            return std::hypotf(p.x - (a.x + t * dx), p.y - (a.y + t * dy));
        }

        bool PointInQuad(const ImVec2& p, const ImVec2& a, const ImVec2& b, const ImVec2& c, const ImVec2& d) noexcept
        {
            auto cross2 = [](const ImVec2& o, const ImVec2& u, const ImVec2& v) {
                return (u.x - o.x) * (v.y - o.y) - (u.y - o.y) * (v.x - o.x);
            };
            const float s1 = cross2(p, a, b);
            const float s2 = cross2(p, b, c);
            const float s3 = cross2(p, c, d);
            const float s4 = cross2(p, d, a);
            const bool neg = (s1 < 0) || (s2 < 0) || (s3 < 0) || (s4 < 0);
            const bool pos = (s1 > 0) || (s2 > 0) || (s3 > 0) || (s4 > 0);
            return !(neg && pos);
        }

        float SnapValue(float v, float step) noexcept
        {
            if (step <= 1e-5f) return v;
            return std::round(v / step) * step;
        }

        float WrapDeg(float d) noexcept
        {
            d = std::fmod(d, 360.0f);
            return (d < 0.0f) ? (d + 360.0f) : d;
        }

        RE::NiPoint3 Normalize(const RE::NiPoint3& v, const RE::NiPoint3& fb = { 1.0f, 0.0f, 0.0f }) noexcept
        {
            const float l = v.Length();
            return (l > 1e-5f) ? (v / l) : fb;
        }

        RE::NiPoint3 Cross(const RE::NiPoint3& a, const RE::NiPoint3& b) noexcept
        {
            return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
        }

        void DrawPill(ImDrawList* dl, const ImVec2& pos, std::string_view text)
        {
            const ImVec2 sz = ImGui::CalcTextSize(text.data(), text.data() + text.size());
            const ImVec2 mn(pos.x + 14.0f, pos.y - sz.y - 14.0f);
            const ImVec2 mx(mn.x + sz.x + 14.0f, mn.y + sz.y + 8.0f);
            dl->AddRectFilled(mn, mx, IM_COL32(18, 19, 22, 232), 6.0f);
            dl->AddRect(mn, mx, IM_COL32(255, 196, 64, 240), 6.0f, 0, 1.4f);
            dl->AddText(ImVec2(mn.x + 7.0f, mn.y + 4.0f), IM_COL32(248, 248, 250, 255), text.data(), text.data() + text.size());
        }
    }

    EditorGizmo& EditorGizmo::Get()
    {
        static EditorGizmo instance;
        return instance;
    }

    void EditorGizmo::ResetDrag()
    {
        resetRequested_.store(true, std::memory_order_release);
    }

    void EditorGizmo::ClearDragState()
    {
        dragging_ = false;
        activeHandle_ = Handle::kNone;
        hoveredHandle_ = Handle::kNone;
        dragId_.clear();
        dragDirty_ = false;
    }

    void EditorGizmo::ProcessPendingReset()
    {
        if (resetRequested_.exchange(false, std::memory_order_acq_rel)) {
            ClearDragState();
        }
    }

    bool EditorGizmo::GetLivePose(const std::string& id, PresetEntry& out) const
    {
        if (resetRequested_.load(std::memory_order_acquire)) {
            return false;
        }
        if (dragging_ && dragId_ == id && !id.empty()) {
            out = dragCurrent_;
            return true;
        }
        return false;
    }

    void EditorGizmo::DispatchLiveUpdate(const PresetEntry& entry, bool force)
    {
        if (!force && taskPending_.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        PresetEntry copy = entry;
        if (auto* tasks = SKSE::GetTaskInterface()) {
            tasks->AddTask([this, copy] {
                try {
                    auto* player = RE::PlayerCharacter::GetSingleton();
                    auto* cell = player ? player->GetParentCell() : nullptr;
                    RE::TESObjectCELL* target = cell;
                    if (cell && !cell->IsInteriorCell()) {
                        if (auto* tes = RE::TES::GetSingleton()) {
                            if (auto* exact = tes->GetCell({ copy.posX, copy.posY, copy.posZ }); exact && exact->IsAttached()) {
                                target = exact;
                            }
                        }
                    }
                    PresetStore::Get().UpdateEntry(
                        copy.id, copy.kind, { copy.posX, copy.posY, copy.posZ }, copy.yawDeg, copy.floorZ, target, false);
                } catch (const std::exception& e) {
                    logger::error("[EditorGizmo] Live update exception: {}", e.what());
                } catch (...) {
                    logger::error("[EditorGizmo] Unknown live update exception");
                }
                taskPending_.store(false, std::memory_order_release);
            });
        } else {
            taskPending_.store(false, std::memory_order_release);
        }
    }

    bool EditorGizmo::RenderAndHandleInput(
        const PresetEntry& selected,
        EditorTool tool,
        const SettingsData& cfg,
        bool snapEnabled,
        float viewW,
        float viewH,
        bool canInteract)
    {
        ProcessPendingReset();
        if (tool != EditorTool::kSelectMove && tool != EditorTool::kSelectRotate) {
            if (dragging_) ClearDragState();
            hoveredHandle_ = Handle::kNone;
            return false;
        }
        if (dragging_ && dragId_ != selected.id) {
            ClearDragState();
        }
        auto* cam = RE::Main::WorldRootCamera();
        if (!cam) {
            hoveredHandle_ = Handle::kNone;
            return false;
        }

        const PresetEntry& cur = (dragging_ && dragId_ == selected.id) ? dragCurrent_ : selected;
        const RE::NiPoint3 origin = (cur.kind == MarkerKind::kSit)
            ? RE::NiPoint3{ cur.posX, cur.posY, Math::SitSeatZFromMarkerZ(cur.posZ) }
            : RE::NiPoint3{ cur.posX, cur.posY, cur.floorZ + 44.0f };

        ImVec2 orig2D{};
        if (!ProjectPoint(cam, origin, viewW, viewH, orig2D)) {
            if (!dragging_) hoveredHandle_ = Handle::kNone;
            return dragging_;
        }

        const float camDist = (origin - cam->world.translate).Length();
        const float armLen = dragging_ ? dragArmLen_ : std::clamp(camDist * 0.16f, 22.0f, 160.0f);

        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        const ImGuiIO& io = ImGui::GetIO();
        const ImVec2 mouse = io.MousePos;
        const bool lmbDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        const bool lmbClicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        const bool fineMod = (::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        const bool snapMod = snapEnabled || ((::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0);
        const float fineMult = fineMod ? 0.25f : 1.0f;

        if (dragging_ && !lmbDown) {
            if (dragDirty_) {
                DispatchLiveUpdate(dragCurrent_, true);
                EditorMode::Get().QueueRecordUndoStep(dragId_, dragStart_, dragCurrent_);
            }
            ClearDragState();
        }

        hoveredHandle_ = Handle::kNone;
        std::string pillText;

        const RE::NiPoint3 axX{ 1.0f, 0.0f, 0.0f };
        const RE::NiPoint3 axY{ 0.0f, 1.0f, 0.0f };
        const RE::NiPoint3 axZ{ 0.0f, 0.0f, 1.0f };

        if (tool == EditorTool::kSelectMove) {
            ImVec2 tipX{}, tipY{}, tipZ{};
            const bool okX = ProjectPoint(cam, origin + axX * armLen, viewW, viewH, tipX);
            const bool okY = ProjectPoint(cam, origin + axY * armLen, viewW, viewH, tipY);
            const bool okZ = ProjectPoint(cam, origin + axZ * armLen, viewW, viewH, tipZ);

            const float p0 = 0.22f * armLen;
            const float p1 = 0.44f * armLen;
            ImVec2 q0{}, q1{}, q2{}, q3{};
            const bool okQuad =
                ProjectPoint(cam, origin + axX * p0 + axY * p0, viewW, viewH, q0) &&
                ProjectPoint(cam, origin + axX * p1 + axY * p0, viewW, viewH, q1) &&
                ProjectPoint(cam, origin + axX * p1 + axY * p1, viewW, viewH, q2) &&
                ProjectPoint(cam, origin + axX * p0 + axY * p1, viewW, viewH, q3);

            if (!dragging_ && canInteract) {
                if (Dist2D(mouse, orig2D) <= kCenterHitRadiusPx) {
                    hoveredHandle_ = Handle::kScreenFree;
                } else if (okQuad && PointInQuad(mouse, q0, q1, q2, q3)) {
                    hoveredHandle_ = Handle::kPlaneXY;
                } else {
                    float best = kAxisHitRadiusPx;
                    if (okX) {
                        const float d = DistPointToSegment(mouse, orig2D, tipX);
                        if (d < best) { best = d; hoveredHandle_ = Handle::kAxisX; }
                    }
                    if (okY) {
                        const float d = DistPointToSegment(mouse, orig2D, tipY);
                        if (d < best) { best = d; hoveredHandle_ = Handle::kAxisY; }
                    }
                    if (okZ) {
                        const float d = DistPointToSegment(mouse, orig2D, tipZ);
                        if (d < best) { best = d; hoveredHandle_ = Handle::kAxisZ; }
                    }
                }

                if (hoveredHandle_ != Handle::kNone && lmbClicked) {
                    dragging_ = true;
                    activeHandle_ = hoveredHandle_;
                    dragId_ = selected.id;
                    dragStart_ = selected;
                    dragCurrent_ = selected;
                    dragStartMouse_ = mouse;
                    dragOrigin2D_ = orig2D;
                    dragArmLen_ = armLen;
                    dragBasisX2D_ = okX ? (tipX - orig2D) : ImVec2(1.0f, 0.0f);
                    dragBasisY2D_ = okY ? (tipY - orig2D) : ImVec2(0.0f, -1.0f);
                    if (activeHandle_ == Handle::kAxisX) {
                        dragAxisWorld_ = axX;
                        dragAxisScreen_ = dragBasisX2D_;
                    } else if (activeHandle_ == Handle::kAxisY) {
                        dragAxisWorld_ = axY;
                        dragAxisScreen_ = dragBasisY2D_;
                    } else if (activeHandle_ == Handle::kAxisZ) {
                        dragAxisWorld_ = axZ;
                        dragAxisScreen_ = okZ ? (tipZ - orig2D) : ImVec2(0.0f, -1.0f);
                    } else if (activeHandle_ == Handle::kScreenFree) {
                        const RE::NiPoint3 fwd = Normalize(origin - cam->world.translate, { 0.0f, 1.0f, 0.0f });
                        dragCamRight_ = Normalize(Cross(fwd, { 0.0f, 0.0f, 1.0f }), { 1.0f, 0.0f, 0.0f });
                        dragCamUp_ = Normalize(Cross(dragCamRight_, fwd), { 0.0f, 0.0f, 1.0f });
                        ImVec2 pr{};
                        dragPxPerUnit_ = ProjectPoint(cam, origin + dragCamRight_ * 20.0f, viewW, viewH, pr)
                            ? std::max(0.25f, Dist2D(orig2D, pr) / 20.0f)
                            : 2.0f;
                    }
                    dragDirty_ = false;
                }
            }

            if (dragging_) {
                const ImVec2 dm = mouse - dragStartMouse_;
                RE::NiPoint3 delta{};
                if (activeHandle_ == Handle::kAxisX || activeHandle_ == Handle::kAxisY || activeHandle_ == Handle::kAxisZ) {
                    const float lenSq = std::max(64.0f, dragAxisScreen_.x * dragAxisScreen_.x + dragAxisScreen_.y * dragAxisScreen_.y);
                    float dist = ((dm.x * dragAxisScreen_.x + dm.y * dragAxisScreen_.y) / lenSq) * dragArmLen_ * fineMult;
                    if (snapMod) dist = SnapValue(dist, cfg.editorGridStep);
                    delta = dragAxisWorld_ * dist;
                    const char* lbl = (activeHandle_ == Handle::kAxisX) ? "X" : (activeHandle_ == Handle::kAxisY ? "Y" : "Z");
                    pillText = std::format("Move {}: {:+.1f}", lbl, dist);
                } else if (activeHandle_ == Handle::kPlaneXY) {
                    const float det = dragBasisX2D_.x * dragBasisY2D_.y - dragBasisX2D_.y * dragBasisY2D_.x;
                    if (std::fabs(det) > 25.0f) {
                        float tx = std::clamp((dm.x * dragBasisY2D_.y - dm.y * dragBasisY2D_.x) / det, -25.0f, 25.0f) * dragArmLen_ * fineMult;
                        float ty = std::clamp((dragBasisX2D_.x * dm.y - dragBasisX2D_.y * dm.x) / det, -25.0f, 25.0f) * dragArmLen_ * fineMult;
                        if (snapMod) {
                            tx = SnapValue(tx, cfg.editorGridStep);
                            ty = SnapValue(ty, cfg.editorGridStep);
                        }
                        delta = { tx, ty, 0.0f };
                        pillText = std::format("Move XY: {:+.1f}, {:+.1f}", tx, ty);
                    }
                } else if (activeHandle_ == Handle::kScreenFree) {
                    float ur = (dm.x / dragPxPerUnit_) * fineMult;
                    float uu = (-dm.y / dragPxPerUnit_) * fineMult;
                    if (snapMod) {
                        ur = SnapValue(ur, cfg.editorGridStep);
                        uu = SnapValue(uu, cfg.editorGridStep);
                    }
                    delta = dragCamRight_ * ur + dragCamUp_ * uu;
                    pillText = std::format("Move: {:+.1f}, {:+.1f}, {:+.1f}", delta.x, delta.y, delta.z);
                }
                if (std::hypotf(dm.x, dm.y) >= 2.0f || dragDirty_) {
                    dragCurrent_ = dragStart_;
                    dragCurrent_.posX += delta.x;
                    dragCurrent_.posY += delta.y;
                    dragCurrent_.posZ += delta.z;
                    dragCurrent_.floorZ += delta.z;
                    dragDirty_ = true;
                    DispatchLiveUpdate(dragCurrent_, false);
                }
            }

            const Handle hot = dragging_ ? activeHandle_ : hoveredHandle_;
            if (okQuad) {
                const bool qHot = (hot == Handle::kPlaneXY);
                bg->AddQuadFilled(q0, q1, q2, q3, qHot ? IM_COL32(255, 196, 64, 120) : IM_COL32(255, 196, 64, 48));
                bg->AddQuad(q0, q1, q2, q3, qHot ? IM_COL32(255, 220, 96, 255) : IM_COL32(255, 196, 64, 190), qHot ? 2.2f : 1.3f);
            }

            auto drawAxis = [&](bool ok, const ImVec2& tip, Handle h, ImU32 baseCol, const char* lbl) {
                if (!ok) return;
                const bool isHot = (hot == h);
                const ImU32 col = isHot ? IM_COL32(255, 214, 70, 255) : baseCol;
                const float thick = isHot ? 4.2f : 2.8f;
                bg->AddLine(orig2D, tip, IM_COL32(0, 0, 0, 180), thick + 2.0f);
                bg->AddLine(orig2D, tip, col, thick);
                const ImVec2 d = tip - orig2D;
                const float len = std::hypotf(d.x, d.y);
                if (len > 12.0f) {
                    const ImVec2 u(d.x / len, d.y / len);
                    const ImVec2 p(-u.y, u.x);
                    const float hl = isHot ? 14.0f : 11.0f;
                    const float hw = isHot ? 6.0f : 4.8f;
                    const ImVec2 base = tip - u * hl;
                    bg->AddTriangleFilled(tip, base + p * hw, base - p * hw, col);
                    bg->AddText(tip + u * 10.0f - ImVec2(4.0f, 7.0f), col, lbl);
                }
            };
            drawAxis(okX, tipX, Handle::kAxisX, IM_COL32(236, 76, 76, 240), "X");
            drawAxis(okY, tipY, Handle::kAxisY, IM_COL32(72, 206, 112, 240), "Y");
            drawAxis(okZ, tipZ, Handle::kAxisZ, IM_COL32(74, 158, 255, 240), "Z");

            const bool cHot = (hot == Handle::kScreenFree);
            bg->AddCircleFilled(orig2D, cHot ? 9.5f : 7.5f, cHot ? IM_COL32(255, 196, 64, 240) : IM_COL32(24, 25, 29, 230), 20);
            bg->AddCircle(orig2D, cHot ? 9.5f : 7.5f, IM_COL32(255, 196, 64, 255), 20, 2.0f);
        } else {
            // Rotate Yaw around world Z
            constexpr int kSegs = 48;
            const float rad = armLen * 0.85f;
            ImVec2 pts[kSegs + 1]{};
            bool okPts[kSegs + 1]{};
            for (int i = 0; i <= kSegs; ++i) {
                const float th = (static_cast<float>(i) / static_cast<float>(kSegs)) * Math::kTwoPi;
                okPts[i] = ProjectPoint(cam, origin + RE::NiPoint3{ std::cos(th) * rad, std::sin(th) * rad, 0.0f }, viewW, viewH, pts[i]);
            }

            if (!dragging_ && canInteract) {
                float best = kRingHitRadiusPx;
                for (int i = 0; i < kSegs; ++i) {
                    if (!okPts[i] || !okPts[i + 1]) continue;
                    const float d = DistPointToSegment(mouse, pts[i], pts[i + 1]);
                    if (d < best) {
                        best = d;
                        hoveredHandle_ = Handle::kRingZ;
                    }
                }
                if (hoveredHandle_ == Handle::kRingZ && lmbClicked) {
                    dragging_ = true;
                    activeHandle_ = Handle::kRingZ;
                    dragId_ = selected.id;
                    dragStart_ = selected;
                    dragCurrent_ = selected;
                    dragOrigin2D_ = orig2D;
                    dragArmLen_ = armLen;
                    dragPrevAngle_ = std::atan2(mouse.y - orig2D.y, mouse.x - orig2D.x);
                    dragAccumYawDeg_ = 0.0f;
                    dragDirty_ = false;
                }
            }

            if (dragging_) {
                const float curA = std::atan2(mouse.y - dragOrigin2D_.y, mouse.x - dragOrigin2D_.x);
                float stepA = curA - dragPrevAngle_;
                while (stepA > Math::kPi) stepA -= Math::kTwoPi;
                while (stepA < -Math::kPi) stepA += Math::kTwoPi;
                dragPrevAngle_ = curA;
                // Skyrim Z yaw increases clockwise when viewed from above.
                dragAccumYawDeg_ += stepA * Math::kRadToDeg * fineMult;
                float newYaw = dragStart_.yawDeg + dragAccumYawDeg_;
                if (snapMod) newYaw = SnapValue(newYaw, cfg.editorRotStepDeg);
                newYaw = WrapDeg(newYaw);
                pillText = std::format("Yaw: {:.1f} deg", newYaw);
                if (std::fabs(dragAccumYawDeg_) > 0.2f || dragDirty_) {
                    dragCurrent_ = dragStart_;
                    dragCurrent_.yawDeg = newYaw;
                    dragDirty_ = true;
                    DispatchLiveUpdate(dragCurrent_, false);
                }
            }

            const bool isHot = dragging_ || hoveredHandle_ == Handle::kRingZ;
            const ImU32 col = isHot ? IM_COL32(255, 214, 70, 255) : IM_COL32(82, 178, 255, 235);
            for (int i = 0; i < kSegs; ++i) {
                if (okPts[i] && okPts[i + 1]) {
                    bg->AddLine(pts[i], pts[i + 1], IM_COL32(0, 0, 0, 160), (isHot ? 4.0f : 2.8f) + 1.5f);
                    bg->AddLine(pts[i], pts[i + 1], col, isHot ? 4.0f : 2.8f);
                }
            }
            const Math::Vec3 fwd = Math::ForwardFromYaw(cur.yawDeg * Math::kDegToRad);
            const Math::Vec3 facing = (cur.kind == MarkerKind::kRailLean) ? -fwd : fwd;
            ImVec2 fTip{};
            if (ProjectPoint(cam, origin + RE::NiPoint3{ facing.x * rad, facing.y * rad, 0.0f }, viewW, viewH, fTip)) {
                bg->AddLine(orig2D, fTip, IM_COL32(255, 196, 64, 245), 3.0f);
                bg->AddCircleFilled(fTip, 5.0f, IM_COL32(255, 196, 64, 255), 14);
            }
            bg->AddCircleFilled(orig2D, 4.5f, col, 16);
        }

        if (dragging_ && !pillText.empty()) {
            DrawPill(bg, mouse, pillText);
        }

        return dragging_ || hoveredHandle_ != Handle::kNone;
    }
}
