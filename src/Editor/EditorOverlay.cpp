#include "PCH.h"
#include "Editor/EditorOverlay.h"

#include "Core/MathUtils.h"
#include "Core/Settings.h"
#include "Editor/BodyPose.h"
#include "Editor/EditorGizmo.h"
#include "Editor/EditorMode.h"
#include "World/MarkerManager.h"
#include "World/PresetStore.h"

#include <d3d11.h>

#define IMGUI_DEFINE_MATH_OPERATORS
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace DynamicSitAndLean::Editor
{
    namespace
    {
        constexpr int kMaxImGuiInitFailures = 5;

        class ScopedContext
        {
        public:
            explicit ScopedContext(ImGuiContext* ours)
            {
                if (!ours) return;
                prev_ = ImGui::GetCurrentContext();
                if (prev_ != ours) {
                    ImGui::SetCurrentContext(ours);
                    switched_ = true;
                }
            }
            ~ScopedContext()
            {
                if (switched_) {
                    ImGui::SetCurrentContext(prev_);
                }
            }
            ScopedContext(const ScopedContext&) = delete;
            ScopedContext& operator=(const ScopedContext&) = delete;

        private:
            ImGuiContext* prev_{ nullptr };
            bool          switched_{ false };
        };

        const char* Tr(const SettingsData& cfg, const char* en, const char* ru) noexcept
        {
            return (cfg.language == Language::kRussian) ? ru : en;
        }

        const char* KindName(MarkerKind k) noexcept
        {
            switch (k) {
            case MarkerKind::kSit: return "SIT";
            case MarkerKind::kWallLean: return "WALL";
            case MarkerKind::kRailLean: return "RAIL";
            }
            return "SIT";
        }

        void ApplyEditorStyle(ImGuiStyle& st)
        {
            ImGui::StyleColorsDark(&st);
            st.WindowRounding = 8.0f;
            st.FrameRounding = 4.0f;
            st.GrabRounding = 4.0f;
            st.ScrollbarRounding = 6.0f;
            st.WindowBorderSize = 1.0f;
            st.WindowPadding = ImVec2(10.0f, 10.0f);
            st.FramePadding = ImVec2(7.0f, 4.0f);
            st.ItemSpacing = ImVec2(6.0f, 5.0f);
            st.Colors[ImGuiCol_WindowBg] = ImVec4(0.08f, 0.09f, 0.11f, 0.92f);
            st.Colors[ImGuiCol_TitleBg] = ImVec4(0.10f, 0.11f, 0.14f, 0.95f);
            st.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.14f, 0.16f, 0.21f, 0.98f);
            st.Colors[ImGuiCol_Border] = ImVec4(0.32f, 0.36f, 0.44f, 0.65f);
            st.Colors[ImGuiCol_Button] = ImVec4(0.18f, 0.21f, 0.27f, 0.95f);
            st.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.28f, 0.34f, 0.45f, 1.0f);
            st.Colors[ImGuiCol_ButtonActive] = ImVec4(0.91f, 0.52f, 0.18f, 0.95f);
            st.Colors[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.16f, 0.20f, 0.95f);
            st.Colors[ImGuiCol_CheckMark] = ImVec4(0.96f, 0.66f, 0.24f, 1.0f);
            st.Colors[ImGuiCol_SliderGrab] = ImVec4(0.91f, 0.56f, 0.20f, 1.0f);
        }

        bool Project(RE::NiCamera* cam, const RE::NiPoint3& pt, float vw, float vh, ImVec2& out)
        {
            if (!cam || vw <= 1.0f || vh <= 1.0f) return false;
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

        void DrawLine3D(ImDrawList* dl, RE::NiCamera* cam, float vw, float vh,
                        const RE::NiPoint3& a, const RE::NiPoint3& b, ImU32 col, float thick)
        {
            ImVec2 sa{}, sb{};
            if (Project(cam, a, vw, vh, sa) && Project(cam, b, vw, vh, sb)) {
                dl->AddLine(sa, sb, col, thick);
            }
        }

        void DrawRing3D(ImDrawList* dl, RE::NiCamera* cam, float vw, float vh,
                        const RE::NiPoint3& c, float r, ImU32 col, float thick, int segs = 20)
        {
            RE::NiPoint3 prev{ c.x + r, c.y, c.z };
            for (int i = 1; i <= segs; ++i) {
                const float a = (static_cast<float>(i) / static_cast<float>(segs)) * Math::kTwoPi;
                const RE::NiPoint3 cur{ c.x + std::cos(a) * r, c.y + std::sin(a) * r, c.z };
                DrawLine3D(dl, cam, vw, vh, prev, cur, col, thick);
                prev = cur;
            }
        }

        void DrawArrow3D(ImDrawList* dl, RE::NiCamera* cam, float vw, float vh,
                         const RE::NiPoint3& o, const Math::Vec3& dir, float len, ImU32 col, float thick)
        {
            const Math::Vec3 d = Math::SafeNormalize({ dir.x, dir.y, 0.0f }, { 0.0f, 1.0f, 0.0f });
            const Math::Vec3 side{ -d.y, d.x, 0.0f };
            const Math::Vec3 base = Math::ToVec3(o);
            const Math::Vec3 tip = base + d * len;
            DrawLine3D(dl, cam, vw, vh, o, Math::ToNi(tip), col, thick);
            DrawLine3D(dl, cam, vw, vh, Math::ToNi(tip), Math::ToNi(tip - d * 8.0f + side * 4.5f), col, thick);
            DrawLine3D(dl, cam, vw, vh, Math::ToNi(tip), Math::ToNi(tip - d * 8.0f - side * 4.5f), col, thick);
        }

        void DrawMarkerLabel3D(ImDrawList* dl, RE::NiCamera* cam, float vw, float vh,
                               const RE::NiPoint3& p, ImU32 col, const std::string& text)
        {
            ImVec2 sp{};
            if (!Project(cam, p, vw, vh, sp)) return;
            const ImVec2 sz = ImGui::CalcTextSize(text.c_str(), text.c_str() + text.size());
            const ImVec2 mn(sp.x - sz.x * 0.5f - 5.0f, sp.y - sz.y - 12.0f);
            const ImVec2 mx(mn.x + sz.x + 10.0f, mn.y + sz.y + 6.0f);
            dl->AddRectFilled(mn, mx, IM_COL32(12, 13, 16, 210), 4.0f);
            dl->AddRect(mn, mx, col, 4.0f, 0, 1.0f);
            dl->AddText(ImVec2(mn.x + 5.0f, mn.y + 3.0f), col, text.c_str(), text.c_str() + text.size());
        }

        // --- Human silhouette -------------------------------------------------
        // Local (f, z) of BodyPose maps into world through the marker's facing
        // direction, so the figure is drawn in profile and reads as a pose.

        bool LocalToScreen(RE::NiCamera* cam, float vw, float vh, const RE::NiPoint3& base,
                           const Math::Vec3& fwd, float f, float z, ImVec2& out)
        {
            const RE::NiPoint3 w{ base.x + fwd.x * f, base.y + fwd.y * f, base.z + z };
            return Project(cam, w, vw, vh, out);
        }

        void DrawLimb(ImDrawList* dl, RE::NiCamera* cam, float vw, float vh, const RE::NiPoint3& base,
                      const Math::Vec3& fwd, const Limb& l, ImU32 fill, ImU32 line, float thick)
        {
            const float df = l.b.f - l.a.f;
            const float dz = l.b.z - l.a.z;
            const float len = std::sqrt(df * df + dz * dz);
            if (len < 0.01f) {
                return;
            }
            const float nf = -dz / len * l.halfWidth;
            const float nz = df / len * l.halfWidth;
            ImVec2 q[4]{};
            if (!LocalToScreen(cam, vw, vh, base, fwd, l.a.f + nf, l.a.z + nz, q[0]) ||
                !LocalToScreen(cam, vw, vh, base, fwd, l.b.f + nf, l.b.z + nz, q[1]) ||
                !LocalToScreen(cam, vw, vh, base, fwd, l.b.f - nf, l.b.z - nz, q[2]) ||
                !LocalToScreen(cam, vw, vh, base, fwd, l.a.f - nf, l.a.z - nz, q[3])) {
                return;
            }
            dl->AddConvexPolyFilled(q, 4, fill);
            dl->AddPolyline(q, 4, line, ImDrawFlags_Closed, thick * 0.6f);
        }

        void DrawBody3D(ImDrawList* dl, RE::NiCamera* cam, float vw, float vh,
                        const RE::NiPoint3& floorPt, float yawRad, const BodyPose& pose,
                        ImU32 col, float thick, bool facesBackward = false)
        {
            const Math::Vec3 fwd = Math::ForwardFromYaw(yawRad);
            const ImU32 fill = (col & 0x00FFFFFFu) | (static_cast<ImU32>(110) << 24);
            for (int i = 0; i < pose.limbCount; ++i) {
                DrawLimb(dl, cam, vw, vh, floorPt, fwd, pose.limbs[i], fill, col, thick);
            }
            // Head: a circle in the same profile plane, so it follows the pose.
            constexpr int kHeadSegs = 14;
            ImVec2 pts[kHeadSegs]{};
            bool ok = true;
            for (int i = 0; i < kHeadSegs && ok; ++i) {
                const float a = (static_cast<float>(i) / static_cast<float>(kHeadSegs)) * Math::kTwoPi;
                ok = LocalToScreen(cam, vw, vh, floorPt, fwd,
                                   pose.head.f + std::cos(a) * pose.headR,
                                   pose.head.z + std::sin(a) * pose.headR, pts[i]);
            }
            if (ok) {
                dl->AddConvexPolyFilled(pts, kHeadSegs, fill);
                dl->AddPolyline(pts, kHeadSegs, col, ImDrawFlags_Closed, thick * 0.6f);
            }
            // Ground ring and facing arrow stay: they are what shows where the
            // marker actually stands and which way the NPC will face.
            DrawRing3D(dl, cam, vw, vh, floorPt, 13.0f, col, thick * 0.55f, 16);
            // RailLeanMarker has the NPC looking toward the rail, i.e. along -fwd.
            const Math::Vec3 look = facesBackward ? Math::Vec3{ -fwd.x, -fwd.y, 0.0f } : fwd;
            DrawArrow3D(dl, cam, vw, vh, { floorPt.x, floorPt.y, floorPt.z + 4.0f }, look, 30.0f, col, thick * 0.8f);
        }

        void DrawSitBox(ImDrawList* dl, RE::NiCamera* cam, float vw, float vh,
                        const RE::NiPoint3& seatPt, float yawRad, float floorZ, ImU32 col, float thick)
        {
            const RE::NiPoint3 floorPt{ seatPt.x, seatPt.y, floorZ };
            DrawBody3D(dl, cam, vw, vh, floorPt, yawRad,
                       MakeBodyPose(MarkerKind::kSit, seatPt.z - floorZ), col, thick);
        }

        void DrawLeanFrame(ImDrawList* dl, RE::NiCamera* cam, float vw, float vh,
                           const RE::NiPoint3& pos, float yawRad, float floorZ, bool isRail, ImU32 col, float thick)
        {
            const RE::NiPoint3 floorPt{ pos.x, pos.y, floorZ };
            DrawBody3D(dl, cam, vw, vh, floorPt, yawRad,
                       MakeBodyPose(isRail ? MarkerKind::kRailLean : MarkerKind::kWallLean, 0.0f), col, thick, isRail);
        }

        void DrawSceneMarkers(ImDrawList* bg, RE::NiCamera* cam, float vw, float vh,
                              const EditorSnapshot& snap, const SettingsData& cfg)
        {
            const auto markers = MarkerManager::Get().GetSnapshot();
            const RE::NiPoint3 camPos = cam->world.translate;
            const float maxDistSq = cfg.debugMaxDistance * cfg.debugMaxDistance;

            for (const auto& m : markers) {
                const float dx = m.pos.x - camPos.x;
                const float dy = m.pos.y - camPos.y;
                const float dz = m.pos.z - camPos.z;
                if ((dx * dx + dy * dy + dz * dz) > maxDistSq) {
                    continue;
                }

                const bool isPreset = (m.source == MarkerSource::kPreset);
                const bool isSelected = isPreset && !snap.selectedPresetId.empty() && m.presetId == snap.selectedPresetId;
                // Highlight whatever the cursor is over, auto markers included, so the
                // cursor visibly lands on something before the user clicks.
                const bool isHovered =
                    (isPreset && !snap.hoveredPresetId.empty() && m.presetId == snap.hoveredPresetId) ||
                    (snap.hoveredMarkerID != 0 && m.refID == snap.hoveredMarkerID);
                const bool isOccupied = static_cast<bool>(m.occupiedBy);

                RE::NiPoint3 drawPos = m.pos;
                float drawYaw = m.yaw;
                float drawFloorZ = m.floorZ;
                MarkerKind drawKind = m.kind;

                PresetEntry live{};
                if (isSelected && EditorGizmo::Get().GetLivePose(m.presetId, live)) {
                    drawPos = { live.posX, live.posY, live.posZ };
                    drawYaw = live.yawDeg * Math::kDegToRad;
                    drawFloorZ = live.floorZ;
                    drawKind = live.kind;
                }

                const std::uint8_t alpha = isPreset ? 235 : 115;
                ImU32 col = IM_COL32(60, 220, 235, alpha);
                if (drawKind == MarkerKind::kWallLean) col = IM_COL32(255, 175, 45, alpha);
                else if (drawKind == MarkerKind::kRailLean) col = IM_COL32(230, 80, 235, alpha);
                if (isOccupied) col = IM_COL32(80, 245, 120, 245);
                // An object stands in the pose's way, so the marker is switched off.
                // Shown rather than hidden: a preset the person placed by hand should
                // say why it is doing nothing instead of vanishing on them.
                if (m.blocked) col = IM_COL32(150, 150, 158, isPreset ? 200 : 110);
                if (isHovered) col = IM_COL32(255, 255, 255, 255);
                if (isSelected) col = IM_COL32(255, 215, 64, 255);

                const float thick = isSelected ? 2.8f : (isHovered ? 2.4f : (isPreset ? 2.0f : 1.3f));
                RE::NiPoint3 labelAnchor = drawPos;
                if (drawKind == MarkerKind::kSit) {
                    const RE::NiPoint3 seatPt{ drawPos.x, drawPos.y, Math::SitSeatZFromMarkerZ(drawPos.z) };
                    DrawSitBox(bg, cam, vw, vh, seatPt, drawYaw, drawFloorZ, col, thick);
                    labelAnchor = { seatPt.x, seatPt.y, seatPt.z + 24.0f };
                } else {
                    DrawLeanFrame(bg, cam, vw, vh, drawPos, drawYaw, drawFloorZ, drawKind == MarkerKind::kRailLean, col, thick);
                    labelAnchor = { drawPos.x, drawPos.y, drawFloorZ + 92.0f };
                }

                if (isSelected || isHovered || isOccupied || isPreset || m.blocked) {
                    std::string tag = std::format("[{}] {}", isPreset ? "P" : "A", KindName(drawKind));
                    if (isOccupied && !m.occupantName.empty()) {
                        tag += " · " + m.occupantName;
                    }
                    if (m.blocked) {
                        tag += std::format(" · blocked: {} ({})",
                            m.blockedByName.empty() ? "object" : m.blockedByName,
                            m.blockedZone.empty() ? "?" : m.blockedZone);
                    }
                    DrawMarkerLabel3D(bg, cam, vw, vh, labelAnchor, col, tag);
                }
            }
        }

        void DrawPreviewGhost(ImDrawList* bg, RE::NiCamera* cam, float vw, float vh,
                              const EditorSnapshot& snap, const SettingsData& cfg)
        {
            if (snap.params.tool != EditorTool::kPlace || !snap.hasPose) {
                return;
            }
            const bool good = snap.onNavMesh || !cfg.requireNavMesh;
            ImU32 col = good ? IM_COL32(90, 255, 130, 235) : IM_COL32(255, 95, 85, 235);
            if (snap.params.pinned) {
                col = IM_COL32(255, 215, 70, 245);
            }

            RE::NiPoint3 labelPt = snap.pos;
            if (snap.params.activeKind == MarkerKind::kSit) {
                const RE::NiPoint3 seatPt{ snap.pos.x, snap.pos.y, Math::SitSeatZFromMarkerZ(snap.pos.z) };
                DrawSitBox(bg, cam, vw, vh, seatPt, snap.yawRad, snap.floorZ, col, 2.5f);
                labelPt = { seatPt.x, seatPt.y, seatPt.z + 28.0f };
            } else {
                DrawLeanFrame(bg, cam, vw, vh, snap.pos, snap.yawRad, snap.floorZ,
                              snap.params.activeKind == MarkerKind::kRailLean, col, 2.5f);
                labelPt = { snap.pos.x, snap.pos.y, snap.floorZ + 96.0f };
            }

            float yawDeg = std::fmod(snap.yawRad * Math::kRadToDeg, 360.0f);
            if (yawDeg < 0.0f) yawDeg += 360.0f;
            std::string pill = std::format("{} | {:.0f}° | {}",
                KindName(snap.params.activeKind),
                yawDeg,
                snap.onNavMesh ? "NavMesh OK" : "NO NAVMESH");
            if (snap.params.pinned) {
                pill += " | PIN";
            }
            DrawMarkerLabel3D(bg, cam, vw, vh, labelPt, col, pill);
        }

        void DrawEditorWindow(const EditorSnapshot& snap, const SettingsData& cfg, bool freeLook, bool& outCloseRequested)
        {
            ImGui::SetNextWindowSize(ImVec2(360.0f, 0.0f), ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowPos(ImVec2(24.0f, 60.0f), ImGuiCond_FirstUseEver);

            bool open = true;
            const std::string title = std::format("{} [{}]###DSLEditor",
                Tr(cfg, "Sit & Lean Marker Editor", "Редактор маркеров Sit & Lean"),
                cfg.editorHotkey);

            if (!ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::End();
                if (!open) {
                    // Close button clicked while collapsed
                    EditorMode::Get().SetPinned(false);
                    outCloseRequested = true;
                }
                return;
            }

            if (freeLook) {
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.30f, 1.0f), "%s",
                    Tr(cfg, "FREE LOOK (release RMB to edit)", "СВОБОДНАЯ КАМЕРА (отпустите ПКМ)"));
            }

            // Location & counters
            ImGui::Text("%s: %s%s",
                Tr(cfg, "Location", "Локация"),
                snap.locationName.empty() ? "-" : snap.locationName.c_str(),
                snap.unsaved ? " *" : "");
            ImGui::TextDisabled("%s: %d  |  %s: %d",
                Tr(cfg, "Preset", "Пресет"), snap.presetCountHere,
                Tr(cfg, "Auto", "Авто"), snap.autoCountHere);

            ImGui::Separator();

            // Placement Mode switcher
            int pm = static_cast<int>(cfg.placementMode);
            if (ImGui::Combo(Tr(cfg, "Mode", "Режим"), &pm,
                    cfg.language == Language::kRussian
                        ? "Гибрид (пресеты + авто)\0Только авто\0Только вручную (пресеты)\0"
                        : "Hybrid (Presets + Auto)\0Auto Only\0Manual Only (Presets)\0")) {
                EditorMode::Get().QueueModeChange(static_cast<PlacementMode>(pm));
            }

            ImGui::Separator();

            // Tools
            auto toolBtn = [&](const char* lbl, EditorTool t) {
                const bool active = (snap.params.tool == t);
                if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.88f, 0.52f, 0.16f, 0.98f));
                if (ImGui::Button(lbl)) EditorMode::Get().SetTool(t);
                if (active) ImGui::PopStyleColor();
            };
            toolBtn(Tr(cfg, "Place (Q)", "Ставить (Q)"), EditorTool::kPlace);
            ImGui::SameLine();
            toolBtn(Tr(cfg, "Move (W)", "Двигать (W)"), EditorTool::kSelectMove);
            ImGui::SameLine();
            toolBtn(Tr(cfg, "Rotate (E)", "Вращать (E)"), EditorTool::kSelectRotate);

            // Kind picker
            auto kindBtn = [&](const char* lbl, MarkerKind k) {
                const bool active = (snap.params.activeKind == k);
                if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.58f, 0.72f, 0.98f));
                if (ImGui::Button(lbl)) EditorMode::Get().SetKind(k);
                if (active) ImGui::PopStyleColor();
            };
            kindBtn(Tr(cfg, "1: Sit", "1: Сидеть"), MarkerKind::kSit);
            ImGui::SameLine();
            kindBtn(Tr(cfg, "2: Wall", "2: Стена"), MarkerKind::kWallLean);
            ImGui::SameLine();
            kindBtn(Tr(cfg, "3: Rail", "3: Перила"), MarkerKind::kRailLean);

            // Toggles
            bool autoAlign = snap.params.autoAlign;
            if (ImGui::Checkbox(Tr(cfg, "Auto-align (N)", "Авто-выравн. (N)"), &autoAlign)) {
                EditorMode::Get().SetAutoAlign(autoAlign);
            }
            ImGui::SameLine();
            bool snapOn = snap.params.snap;
            if (ImGui::Checkbox(Tr(cfg, "Snap (V)", "Сетка (V)"), &snapOn)) {
                EditorMode::Get().SetSnap(snapOn);
            }
            bool pinned = snap.params.pinned;
            if (snap.params.tool == EditorTool::kPlace) {
                if (ImGui::Checkbox(Tr(cfg, "Pin preview (F/MMB)", "Закрепить (F/СКМ)"), &pinned)) {
                    EditorMode::Get().SetPinned(pinned);
                }
                ImGui::SameLine();
                if (ImGui::Button(Tr(cfg, "Drop (G)", "На пол (G)"))) {
                    EditorMode::Get().QueueDropToFloor();
                }
                ImGui::SameLine();
                if (ImGui::Button(Tr(cfg, "Reset (R)", "Сброс (R)"))) {
                    EditorMode::Get().ResetPose();
                }
            }

            // Selected marker inspector
            static bool        s_panelDragActive = false;
            static std::string s_panelDragId;
            static PresetEntry s_panelDragStart{};
            static PresetEntry s_panelDragLast{};

            if (!snap.selectedPresetId.empty()) {
                if (auto entryOpt = PresetStore::Get().GetEntry(snap.selectedPresetId)) {
                    PresetEntry e = *entryOpt;
                    if (s_panelDragActive && s_panelDragId != e.id) {
                        s_panelDragActive = false;
                        s_panelDragId.clear();
                    }

                    ImGui::SeparatorText(Tr(cfg, "Selected Preset Marker", "Выбранный маркер"));
                    int k = static_cast<int>(e.kind);
                    if (ImGui::Combo(Tr(cfg, "Type", "Тип"), &k,
                            cfg.language == Language::kRussian ? "Сидеть (Sit)\0Стена (Wall)\0Перила (Rail)\0" : "Sit\0Wall Lean\0Rail Lean\0")) {
                        e.kind = static_cast<MarkerKind>(k);
                        EditorMode::Get().QueueUpdateSelected(
                            e.kind, { e.posX, e.posY, e.posZ }, e.yawDeg, e.floorZ, true);
                    }

                    const PresetEntry beforeFrame = e;
                    bool continuousChanged = false;
                    bool activated = false;
                    bool deactivatedAfterEdit = false;

                    float posArr[3] = { e.posX, e.posY, e.posZ };
                    if (ImGui::DragFloat3("XYZ", posArr, 0.5f, -300000.0f, 300000.0f, "%.1f")) {
                        const float dz = posArr[2] - e.posZ;
                        e.posX = posArr[0];
                        e.posY = posArr[1];
                        e.posZ = posArr[2];
                        e.floorZ += dz;
                        continuousChanged = true;
                    }
                    activated |= ImGui::IsItemActivated();
                    deactivatedAfterEdit |= ImGui::IsItemDeactivatedAfterEdit();

                    continuousChanged |= ImGui::DragFloat(Tr(cfg, "Floor Z", "Пол Z"), &e.floorZ, 0.5f, -300000.0f, 300000.0f, "%.1f");
                    activated |= ImGui::IsItemActivated();
                    deactivatedAfterEdit |= ImGui::IsItemDeactivatedAfterEdit();

                    continuousChanged |= ImGui::SliderFloat(Tr(cfg, "Yaw°", "Поворот°"), &e.yawDeg, 0.0f, 360.0f, "%.1f");
                    activated |= ImGui::IsItemActivated();
                    deactivatedAfterEdit |= ImGui::IsItemDeactivatedAfterEdit();

                    if (activated) {
                        s_panelDragActive = true;
                        s_panelDragId = e.id;
                        s_panelDragStart = beforeFrame;
                        s_panelDragLast = beforeFrame;
                    }
                    if (continuousChanged) {
                        if (!s_panelDragActive) {
                            s_panelDragActive = true;
                            s_panelDragId = e.id;
                            s_panelDragStart = beforeFrame;
                        }
                        s_panelDragLast = e;
                        EditorMode::Get().QueueUpdateSelected(
                            e.kind, { e.posX, e.posY, e.posZ }, e.yawDeg, e.floorZ, false);
                    }
                    if (deactivatedAfterEdit && s_panelDragActive && s_panelDragId == e.id) {
                        EditorMode::Get().QueueRecordUndoStep(e.id, s_panelDragStart, s_panelDragLast);
                        s_panelDragActive = false;
                        s_panelDragId.clear();
                    } else if (s_panelDragActive && !ImGui::IsAnyItemActive()) {
                        s_panelDragActive = false;
                        s_panelDragId.clear();
                    }

                    if (ImGui::Button(Tr(cfg, "Drop to Floor (G)", "На пол (G)"))) {
                        EditorMode::Get().QueueDropToFloor();
                    }
                    ImGui::SameLine();
                    if (ImGui::Button(Tr(cfg, "Delete (X)", "Удалить (X)"))) {
                        EditorMode::Get().QueueDeleteHoveredOrSelected();
                    }
                }
            } else {
                s_panelDragActive = false;
                s_panelDragId.clear();
            }

            ImGui::SeparatorText(Tr(cfg, "Saved markers", "Сохранённые маркеры"));
            ImGui::TextDisabled("%s", snap.unsaved
                ? Tr(cfg, "Saving...", "Сохраняю...")
                : Tr(cfg, "All changes saved", "Все изменения сохранены"));
            ImGui::BeginDisabled(!snap.canUndo);
            if (ImGui::Button(Tr(cfg, "Undo", "Отмена"))) {
                EditorMode::Get().QueueUndo();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!snap.canRedo);
            if (ImGui::Button(Tr(cfg, "Redo", "Повтор"))) {
                EditorMode::Get().QueueRedo();
            }
            ImGui::EndDisabled();

            if (ImGui::Button(Tr(cfg, "Capture Auto -> Preset", "Зафиксировать авто в пресет"))) {
                EditorMode::Get().QueueCaptureAutoMarkers();
            }
            ImGui::SameLine();
            if (ImGui::Button(Tr(cfg, "Clear Preset", "Очистить пресет"))) {
                EditorMode::Get().QueueClearLocationPreset();
            }
            if (ImGui::Button(Tr(cfg, "Test: Invite Nearest NPC", "Тест: пригласить НПС"))) {
                EditorMode::Get().QueueInviteNpc();
            }

            if (!snap.locationEntries.empty()) {
                ImGui::SeparatorText(Tr(cfg, "Markers in Location", "Маркеры в локации"));
                if (ImGui::BeginChild("DSL_MarkerList", ImVec2(0.0f, 130.0f), ImGuiChildFlags_Borders)) {
                    for (std::size_t i = 0; i < snap.locationEntries.size(); ++i) {
                        const auto& e = snap.locationEntries[i];
                        const bool isSel = (e.id == snap.selectedPresetId);
                        const std::string line = std::format("#{}  {}  ({:.0f},{:.0f},{:.0f})  {:.0f}°",
                            i + 1, KindName(e.kind), e.posX, e.posY, e.posZ, e.yawDeg);
                        if (ImGui::Selectable(line.c_str(), isSel)) {
                            EditorMode::Get().SelectPreset(e.id);
                            if (snap.params.tool == EditorTool::kPlace) {
                                EditorMode::Get().SetTool(EditorTool::kSelectMove);
                            }
                        }
                    }
                }
                ImGui::EndChild();
            }

            ImGui::Separator();
            ImGui::TextDisabled("%s",
                Tr(cfg,
                   "LMB: Place/Select | RMB hold: Look | Wheel: Reach (Shift: Yaw, Alt: Lift) | Arrows: Nudge | Del/X: Delete | Ctrl+S: Save | Esc: Close",
                   "ЛКМ: Ставить/Выбор | ПКМ: Камера | Колесо: Дальность (Shift: Поворот, Alt: Высота) | Стрелки: Сдвиг | Del/X: Удалить | Ctrl+S: Сохранить | Esc: Выход"));

            if (!open) {
                outCloseRequested = true;
            }
            ImGui::End();
        }
    }

    EditorOverlay& EditorOverlay::Get()
    {
        static EditorOverlay instance;
        return instance;
    }

    void EditorOverlay::Install()
    {
        if (hookInstalled_) {
            return;
        }
        try {
            REL::Relocation<std::uintptr_t> target{ RELOCATION_ID(75461, 77246), 0x9 };
            if (*reinterpret_cast<const std::uint8_t*>(target.address()) != 0xE8) {
                logger::error(
                    "[EditorOverlay] Renderer::End+0x9 is not a CALL (0x{:02X}); editor overlay disabled",
                    *reinterpret_cast<const std::uint8_t*>(target.address()));
                return;
            }
            EndFrameHook::orig = SKSE::GetTrampoline().write_call<5>(target.address(), EndFrameHook::thunk);
            hookInstalled_ = true;
            logger::info("[EditorOverlay] Hooked BSGraphics::Renderer::End+0x9 (SE 75461 / AE 77246)");
        } catch (const std::exception& e) {
            logger::error("[EditorOverlay] Install exception: {}", e.what());
        } catch (...) {
            logger::error("[EditorOverlay] Install unknown exception");
        }
    }

    void EditorOverlay::Activate()
    {
        active_.store(true, std::memory_order_release);
    }

    void EditorOverlay::LockGameControls(bool lock)
    {
        auto* cm = RE::ControlMap::GetSingleton();
        if (!cm) {
            return;
        }
        using UEFlag = RE::UserEvents::USER_EVENT_FLAG;
        constexpr std::uint32_t kBlockMask =
            static_cast<std::uint32_t>(UEFlag::kMovement) |
            static_cast<std::uint32_t>(UEFlag::kLooking) |
            static_cast<std::uint32_t>(UEFlag::kActivate) |
            static_cast<std::uint32_t>(UEFlag::kMenu) |
            static_cast<std::uint32_t>(UEFlag::kConsole) |
            static_cast<std::uint32_t>(UEFlag::kPOVSwitch) |
            static_cast<std::uint32_t>(UEFlag::kFighting) |
            static_cast<std::uint32_t>(UEFlag::kSneaking) |
            static_cast<std::uint32_t>(UEFlag::kMainFour) |
            static_cast<std::uint32_t>(UEFlag::kWheelZoom) |
            static_cast<std::uint32_t>(UEFlag::kJumping);

        if (lock) {
            const auto enabled = cm->GetRuntimeData().enabledControls.underlying();
            const auto toDisable = enabled & kBlockMask;
            if (toDisable != 0) {
                cm->ToggleControls(static_cast<UEFlag>(toDisable), false, true);
                disabledControlFlags_ |= toDisable;
            }
        } else if (disabledControlFlags_ != 0) {
            cm->ToggleControls(static_cast<UEFlag>(disabledControlFlags_), true, true);
            disabledControlFlags_ = 0;
        }
    }

    void EditorOverlay::ToggleFromMainThread()
    {
        SetVisibleFromMainThread(!visible_.load(std::memory_order_acquire));
    }

    void EditorOverlay::SetVisibleFromMainThread(bool visible)
    {
        const bool was = visible_.exchange(visible, std::memory_order_acq_rel);
        pendingWheel_.store(0.0f, std::memory_order_relaxed);
        pendingClose_.store(false, std::memory_order_release);
        if (visible && !was) {
            freeLook_.store(false, std::memory_order_release);
            EditorMode::Get().SyncFromSettings(Settings::Get().GetSnapshot());
            EditorMode::Get().QueueRefreshSnapshot();
            LockGameControls(true);
            logger::info("[EditorOverlay] Opened marker editor");
        } else if (!visible) {
            freeLook_.store(false, std::memory_order_release);
            EditorGizmo::Get().ResetDrag();
            EditorMode::Get().SetPinned(false);
            LockGameControls(false);
            if (was) {
                logger::info("[EditorOverlay] Closed marker editor");
            }
        }
    }

    void EditorOverlay::SetFreeLookFromMainThread(bool on)
    {
        if (freeLook_.exchange(on, std::memory_order_acq_rel) == on) {
            return;
        }
        if (visible_.load(std::memory_order_acquire)) {
            LockGameControls(!on);
        }
    }

    void EditorOverlay::ResetOnGameLoad()
    {
        visible_.store(false, std::memory_order_release);
        freeLook_.store(false, std::memory_order_release);
        mouseOverUi_.store(false, std::memory_order_release);
        pendingClose_.store(false, std::memory_order_release);
        pendingClearFreeLook_.store(false, std::memory_order_release);
        hideForMenu_.store(false, std::memory_order_release);
        pendingWheel_.store(0.0f, std::memory_order_relaxed);
        LockGameControls(false);
        disabledControlFlags_ = 0;
        EditorGizmo::Get().ResetDrag();
    }

    void EditorOverlay::ProcessPendingMainThreadActions()
    {
        if (pendingClearFreeLook_.exchange(false, std::memory_order_acq_rel)) {
            SetFreeLookFromMainThread(false);
        }
        if (pendingClose_.exchange(false, std::memory_order_acq_rel)) {
            SetVisibleFromMainThread(false);
        }
        auto* ui = RE::UI::GetSingleton();
        const bool hide = !ui ||
            ui->IsMenuOpen(RE::MainMenu::MENU_NAME) ||
            ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME) ||
            ui->IsMenuOpen(RE::FaderMenu::MENU_NAME) ||
            ui->IsMenuOpen(RE::MapMenu::MENU_NAME);
        hideForMenu_.store(hide, std::memory_order_release);
    }

    void EditorOverlay::AddMouseWheel(float delta)
    {
        float expected = pendingWheel_.load(std::memory_order_relaxed);
        while (!pendingWheel_.compare_exchange_weak(expected, expected + delta, std::memory_order_relaxed)) {
        }
    }

    bool EditorOverlay::InitImGui()
    {
        if (imguiInitialized_) {
            return true;
        }
        if (imguiInitFailures_ >= kMaxImGuiInitFailures) {
            return false;
        }

        auto* data = RE::BSGraphics::Renderer::GetRendererDataSingleton();
        if (!data) {
            return false;
        }
        auto* dev = reinterpret_cast<ID3D11Device*>(data->forwarder);
        auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(data->context);
        auto* hwnd = reinterpret_cast<HWND>(data->renderWindows[0].hWnd);
        if (!dev || !ctx || !hwnd || !::IsWindow(hwnd)) {
            return false;
        }

        device_ = dev;
        context_ = ctx;
        hwnd_ = hwnd;

        IMGUI_CHECKVERSION();
        auto* imCtx = ImGui::CreateContext();
        imguiContext_ = imCtx;
        ScopedContext sc(imCtx);

        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;  // Avoid MO2 VFS stalls on periodic INI saves
        io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;

        constexpr const char* kFontPath = "C:\\Windows\\Fonts\\segoeui.ttf";
        std::error_code ec;
        if (std::filesystem::exists(kFontPath, ec)) {
            static ImVector<ImWchar> s_ranges;
            if (s_ranges.empty()) {
                ImFontGlyphRangesBuilder builder;
                builder.AddRanges(io.Fonts->GetGlyphRangesCyrillic());
                static constexpr ImWchar kExtra[] = { 0x00B0, 0x00B7, 0x2010, 0x2044, 0x2190, 0x21FF, 0x2022, 0x2022, 0 };
                builder.AddRanges(kExtra);
                builder.BuildRanges(&s_ranges);
            }
            io.Fonts->AddFontFromFileTTF(kFontPath, 17.0f, nullptr, s_ranges.Data);
        } else {
            io.Fonts->AddFontDefault();
        }

        ApplyEditorStyle(ImGui::GetStyle());

        const bool win32Ok = ImGui_ImplWin32_Init(hwnd_);
        if (!win32Ok || !ImGui_ImplDX11_Init(dev, ctx)) {
            if (win32Ok) {
                ImGui_ImplWin32_Shutdown();
            }
            ImGui::DestroyContext(imCtx);
            imguiContext_ = nullptr;
            ++imguiInitFailures_;
            logger::error("[EditorOverlay] ImGui backend init failed ({}/{})", imguiInitFailures_, kMaxImGuiInitFailures);
            return false;
        }

        if (!origWndProc_) {
            origWndProc_ = reinterpret_cast<WNDPROC>(
                ::SetWindowLongPtrW(hwnd_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(WndProcHook)));
        }

        imguiInitialized_ = true;
        logger::info("[EditorOverlay] ImGui initialized (HWND=0x{:X}, {}x{})",
            reinterpret_cast<std::uintptr_t>(hwnd_),
            data->renderWindows[0].windowWidth,
            data->renderWindows[0].windowHeight);
        return true;
    }

    void EditorOverlay::RenderFrame()
    {
        if (!imguiInitialized_ || !context_ || !imguiContext_) {
            return;
        }
        if (hideForMenu_.load(std::memory_order_acquire)) {
            mouseOverUi_.store(false, std::memory_order_release);
            return;
        }
        auto* ctx = static_cast<ID3D11DeviceContext*>(context_);

        ID3D11RenderTargetView* boundRTV = nullptr;
        ID3D11DepthStencilView* boundDSV = nullptr;
        ctx->OMGetRenderTargets(1, &boundRTV, &boundDSV);

        bool usedFallback = false;
        ID3D11RenderTargetView* fallbackRTV = nullptr;
        if (!boundRTV) {
            if (auto* data = RE::BSGraphics::Renderer::GetRendererDataSingleton()) {
                fallbackRTV = reinterpret_cast<ID3D11RenderTargetView*>(data->renderWindows[0].renderView);
            }
            if (!fallbackRTV) {
                if (boundDSV) boundDSV->Release();
                return;
            }
            usedFallback = true;
            ctx->OMSetRenderTargets(1, &fallbackRTV, nullptr);
        }

        UINT width = 0, height = 0;
        if (auto* rtv = boundRTV ? boundRTV : fallbackRTV) {
            ID3D11Resource* res = nullptr;
            rtv->GetResource(&res);
            if (res) {
                ID3D11Texture2D* tex = nullptr;
                if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex))) && tex) {
                    D3D11_TEXTURE2D_DESC desc{};
                    tex->GetDesc(&desc);
                    width = desc.Width;
                    height = desc.Height;
                    tex->Release();
                }
                res->Release();
            }
        }
        if (width == 0 || height == 0) {
            if (boundRTV) boundRTV->Release();
            if (boundDSV) boundDSV->Release();
            return;
        }

        {
            ScopedContext sc(static_cast<ImGuiContext*>(imguiContext_));
            ImGuiIO& io = ImGui::GetIO();
            const bool visible = visible_.load(std::memory_order_acquire);
            const bool freeLook = freeLook_.load(std::memory_order_acquire);
            const bool hasFocus = (::GetForegroundWindow() == hwnd_) && !freeLook;
            io.MouseDrawCursor = visible && !freeLook;

            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));

            if (visible && hasFocus) {
                POINT cursor{};
                RECT client{};
                if (::GetCursorPos(&cursor) && ::ScreenToClient(hwnd_, &cursor) && ::GetClientRect(hwnd_, &client)) {
                    const float cw = static_cast<float>(client.right - client.left);
                    const float ch = static_cast<float>(client.bottom - client.top);
                    if (cw > 0.0f && ch > 0.0f) {
                        io.AddMousePosEvent(
                            static_cast<float>(cursor.x) * (static_cast<float>(width) / cw),
                            static_cast<float>(cursor.y) * (static_cast<float>(height) / ch));
                    }
                }
                io.AddMouseButtonEvent(0, (::GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
                io.AddMouseButtonEvent(1, (::GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
                io.AddMouseButtonEvent(2, (::GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0);
                const float wheel = pendingWheel_.exchange(0.0f, std::memory_order_relaxed);
                if (wheel != 0.0f) {
                    io.AddMouseWheelEvent(0.0f, wheel);
                }
            } else {
                pendingWheel_.store(0.0f, std::memory_order_relaxed);
                io.AddMouseButtonEvent(0, false);
                io.AddMouseButtonEvent(1, false);
                io.AddMouseButtonEvent(2, false);
            }

            ImGui::NewFrame();

            const auto cfg = Settings::Get().GetSnapshot();
            const auto snap = EditorMode::Get().GetSnapshot();
            EditorGizmo::Get().ProcessPendingReset();
            ImDrawList* bg = ImGui::GetBackgroundDrawList();
            if (auto* cam = RE::Main::WorldRootCamera()) {
                DrawSceneMarkers(bg, cam, io.DisplaySize.x, io.DisplaySize.y, snap, cfg);
                DrawPreviewGhost(bg, cam, io.DisplaySize.x, io.DisplaySize.y, snap, cfg);
            }

            bool closeRequested = false;
            DrawEditorWindow(snap, cfg, freeLook, closeRequested);
            if (closeRequested) {
                pendingClose_.store(true, std::memory_order_release);
            }

            const bool overUi = io.WantCaptureMouse ||
                                ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) ||
                                ImGui::IsAnyItemHovered() ||
                                ImGui::IsAnyItemActive();
            mouseOverUi_.store(overUi, std::memory_order_release);
            const bool canInteractScene = visible && hasFocus && !overUi;

            bool gizmoCaptured = false;
            if (!snap.selectedPresetId.empty() &&
                (snap.params.tool == EditorTool::kSelectMove || snap.params.tool == EditorTool::kSelectRotate)) {
                if (auto selOpt = PresetStore::Get().GetEntry(snap.selectedPresetId)) {
                    gizmoCaptured = EditorGizmo::Get().RenderAndHandleInput(
                        *selOpt, snap.params.tool, cfg, snap.params.snap,
                        io.DisplaySize.x, io.DisplaySize.y, canInteractScene);
                }
            }

            // Keyboard shortcuts (only when game window has focus, not in free look, and not typing)
            if (hasFocus && !freeLook && !io.WantTextInput) {
                if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                    if (snap.params.pinned) {
                        EditorMode::Get().SetPinned(false);
                    } else {
                        pendingClose_.store(true, std::memory_order_release);
                    }
                }
                if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
                    EditorMode::Get().QueueSavePreset();
                } else if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
                    EditorMode::Get().QueueUndo();
                } else if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Y, false) || (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z, false)))) {
                    EditorMode::Get().QueueRedo();
                } else {
                    if (ImGui::IsKeyPressed(ImGuiKey_Q, false)) EditorMode::Get().SetTool(EditorTool::kPlace);
                    if (ImGui::IsKeyPressed(ImGuiKey_W, false)) EditorMode::Get().SetTool(EditorTool::kSelectMove);
                    if (ImGui::IsKeyPressed(ImGuiKey_E, false)) EditorMode::Get().SetTool(EditorTool::kSelectRotate);
                    if (ImGui::IsKeyPressed(ImGuiKey_1, false)) EditorMode::Get().SetKind(MarkerKind::kSit);
                    if (ImGui::IsKeyPressed(ImGuiKey_2, false)) EditorMode::Get().SetKind(MarkerKind::kWallLean);
                    if (ImGui::IsKeyPressed(ImGuiKey_3, false)) EditorMode::Get().SetKind(MarkerKind::kRailLean);
                    if (ImGui::IsKeyPressed(ImGuiKey_N, false)) EditorMode::Get().SetAutoAlign(!snap.params.autoAlign);
                    if (ImGui::IsKeyPressed(ImGuiKey_V, false)) EditorMode::Get().SetSnap(!snap.params.snap);
                    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) EditorMode::Get().SetPinned(!snap.params.pinned);
                    if (ImGui::IsKeyPressed(ImGuiKey_G, false)) EditorMode::Get().QueueDropToFloor();
                    if (ImGui::IsKeyPressed(ImGuiKey_R, false)) EditorMode::Get().ResetPose();
                    if (ImGui::IsKeyPressed(ImGuiKey_X, false) || ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
                        EditorMode::Get().QueueDeleteHoveredOrSelected();
                    }
                    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
                        if (snap.params.tool == EditorTool::kPlace) {
                            EditorMode::Get().QueuePlaceCurrent();
                        }
                    }

                    const float step = io.KeyCtrl ? 1.0f : (snap.params.snap ? cfg.editorGridStep : 6.0f);
                    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) EditorMode::Get().QueueNudge(step, 0.0f, 0.0f);
                    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) EditorMode::Get().QueueNudge(-step, 0.0f, 0.0f);
                    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) EditorMode::Get().QueueNudge(0.0f, step, 0.0f);
                    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)) EditorMode::Get().QueueNudge(0.0f, -step, 0.0f);
                    if (ImGui::IsKeyPressed(ImGuiKey_PageUp, true)) EditorMode::Get().QueueNudge(0.0f, 0.0f, step);
                    if (ImGui::IsKeyPressed(ImGuiKey_PageDown, true)) EditorMode::Get().QueueNudge(0.0f, 0.0f, -step);
                }
            }

            if (canInteractScene && !gizmoCaptured) {
                if (io.MouseWheel != 0.0f) {
                    EditorMode::Get().AdjustWheel(io.MouseWheel, io.KeyShift, io.KeyAlt, io.KeyCtrl, cfg);
                }
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle) && snap.params.tool == EditorTool::kPlace) {
                    EditorMode::Get().SetPinned(!snap.params.pinned);
                }
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    if (snap.params.tool == EditorTool::kPlace) {
                        EditorMode::Get().QueuePlaceCurrent();
                    } else {
                        EditorMode::Get().QueueSelectAtCursor(io.MousePos.x, io.MousePos.y, io.DisplaySize.x, io.DisplaySize.y);
                    }
                }
            }

            if (canInteractScene || freeLook || snap.params.pinned) {
                const float mx = freeLook ? (io.DisplaySize.x * 0.5f) : io.MousePos.x;
                const float my = freeLook ? (io.DisplaySize.y * 0.5f) : io.MousePos.y;
                EditorMode::Get().QueueCursorTick(mx, my, io.DisplaySize.x, io.DisplaySize.y);
            }

            // Toast notification at bottom-center
            if (const auto toast = EditorMode::Get().GetToast(); !toast.text.empty()) {
                const ImVec2 sz = ImGui::CalcTextSize(toast.text.c_str());
                const ImVec2 center(io.DisplaySize.x * 0.5f, io.DisplaySize.y - 68.0f);
                const ImVec2 mn(center.x - sz.x * 0.5f - 14.0f, center.y - sz.y * 0.5f - 8.0f);
                const ImVec2 mx(center.x + sz.x * 0.5f + 14.0f, center.y + sz.y * 0.5f + 8.0f);
                ImDrawList* fg = ImGui::GetForegroundDrawList();
                fg->AddRectFilled(mn, mx, IM_COL32(16, 18, 22, 232), 6.0f);
                fg->AddRect(mn, mx, IM_COL32(235, 148, 52, 235), 6.0f, 0, 1.4f);
                fg->AddText(ImVec2(mn.x + 14.0f, mn.y + 8.0f), IM_COL32(246, 246, 248, 255), toast.text.c_str());
            }

            ImGui::Render();
            if (const auto* drawData = ImGui::GetDrawData()) {
                ImGui_ImplDX11_RenderDrawData(const_cast<ImDrawData*>(drawData));
            }
        }

        if (boundRTV) {
            ctx->OMSetRenderTargets(1, &boundRTV, boundDSV);
            boundRTV->Release();
        } else if (usedFallback) {
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
        }
        if (boundDSV) {
            boundDSV->Release();
        }
    }

    void EditorOverlay::EndFrameHook::thunk(std::uint32_t windowID)
    {
        auto& self = Get();
        if (!self.active_.load(std::memory_order_acquire)) {
            orig(windowID);
            return;
        }
        try {
            if (self.IsVisible()) {
                if (!self.imguiInitialized_) {
                    self.InitImGui();
                }
                if (self.imguiInitialized_) {
                    self.RenderFrame();
                }
            }
        } catch (const std::exception& e) {
            logger::error("[EditorOverlay] Render exception: {}", e.what());
        } catch (...) {
        }
        orig(windowID);
    }

    LRESULT CALLBACK EditorOverlay::WndProcHook(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        auto& self = Get();
        if (self.imguiInitialized_ && self.visible_.load(std::memory_order_acquire) &&
            !self.freeLook_.load(std::memory_order_acquire) &&
            !self.hideForMenu_.load(std::memory_order_acquire)) {
            if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) {
                return TRUE;  // Wheel comes exclusively from DirectInput hook
            }
            {
                ScopedContext sc(static_cast<ImGuiContext*>(self.imguiContext_));
                if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
                    return TRUE;
                }
            }
            switch (msg) {
            case WM_MOUSEMOVE:
            case WM_LBUTTONDOWN:
            case WM_LBUTTONUP:
            case WM_LBUTTONDBLCLK:
            case WM_RBUTTONDOWN:
            case WM_RBUTTONUP:
            case WM_MBUTTONDOWN:
            case WM_MBUTTONUP:
            case WM_CHAR:
            case WM_KEYDOWN:
            case WM_KEYUP:
                return TRUE;
            default:
                break;
            }
        }
        if (msg == WM_KILLFOCUS) {
            if (self.freeLook_.load(std::memory_order_acquire)) {
                self.pendingClearFreeLook_.store(true, std::memory_order_release);
            }
            if (self.imguiInitialized_) {
                ScopedContext sc(static_cast<ImGuiContext*>(self.imguiContext_));
                ImGui::GetIO().ClearInputKeys();
            }
        }
        return ::CallWindowProcW(origWndProc_, hwnd, msg, wParam, lParam);
    }
}
