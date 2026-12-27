#include "PCH.h"
#include "UI/MenuAndDebugUI.h"

#include "AI/IdleDirector.h"
#include "Core/MathUtils.h"
#include "Core/Settings.h"
#include "Editor/EditorOverlay.h"
#include "Physics/SurfaceScanner.h"
#include "Version.h"
#include "World/MarkerManager.h"
#include "World/NavMeshValidator.h"
#include "World/PresetStore.h"

// Isolate SKSEMenuFramework's inline ImGui wrappers from the linked imgui.lib symbols
// used by EditorOverlay (prevents LNK2005 on variadic ImGui::Text/TextDisabled/etc.).
#define ImGui SmfImGui
#define GetModuleHandle GetModuleHandleW
#pragma warning(push, 0)
#include "SKSEMenuFramework.h"
#pragma warning(pop)
#undef GetModuleHandle

namespace DynamicSitAndLean::UI
{
    namespace
    {
        using RegisterHudElementFn = std::uint64_t (*)(SKSEMenuFramework::Model::RenderFunction);

        constexpr ImU32 PackCol(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) noexcept
        {
            return (static_cast<ImU32>(a) << 24) |
                   (static_cast<ImU32>(b) << 16) |
                   (static_cast<ImU32>(g) << 8) |
                   static_cast<ImU32>(r);
        }

        struct DebugCameraSnap
        {
            float               worldToCam[4][4]{};
            RE::NiRect<float>   port{};
            RE::NiPoint3        playerPos{};
            bool                valid{ false };
            bool                hideOverlay{ false };
        };

        struct DebugMarkerSnap
        {
            RE::FormID   refID{ 0 };
            MarkerKind   kind{ MarkerKind::kSit };
            RE::NiPoint3 pos{};
            RE::NiPoint3 surfacePt{};
            RE::NiPoint3 normal{};
            float        yaw{ 0.0f };
            float        surfaceHeight{ 0.0f };
            float        floorZ{ 0.0f };
            bool         occupied{ false };
            bool         reserved{ false };
            bool         blocked{ false };
            bool         isPreset{ false };
            std::string  occupantName;
        };

        struct DebugRejectedSnap
        {
            MarkerKind   kind{ MarkerKind::kSit };
            RE::NiPoint3 pos{};
            std::string  reason;
        };

        struct FrameSnapshot
        {
            DebugCameraSnap                cam{};
            std::vector<DebugMarkerSnap>   markers;
            std::vector<DebugRejectedSnap> rejected;
            std::string                    cellName;
            double                         lastScanMs{ 0.0 };
            std::size_t                    pendingProbes{ 0 };
            std::size_t                    scannedTiles{ 0 };
            int                            sitCount{ 0 };
            int                            wallCount{ 0 };
            int                            railCount{ 0 };
            int                            presetCount{ 0 };
            int                            autoCount{ 0 };
            int                            occupiedCount{ 0 };
            std::size_t                    directedCount{ 0 };
            std::map<std::string, int>     rejectCounts;
        };

        struct UiState
        {
            std::mutex    snapMutex;
            FrameSnapshot snap{};

            std::mutex  statusMutex;
            std::string actionStatus;

            SettingsData  edit{};
            std::uint64_t editVersion{ 0 };
            bool          editLoaded{ false };
            bool          dirty{ false };

            std::uint64_t hudId{ 0 };
            bool          hudRegistered{ false };
            bool          registered{ false };

            float         telemetryTimer{ 0.0f };
            std::uint64_t lastMarkerGen{ 0 };
        };

        UiState& State()
        {
            static UiState s;
            return s;
        }

        void SetStatus(std::string msg)
        {
            auto& s = State();
            std::scoped_lock lk(s.statusMutex);
            s.actionStatus = std::move(msg);
        }

        std::string GetStatus()
        {
            auto& s = State();
            std::scoped_lock lk(s.statusMutex);
            return s.actionStatus;
        }

        const char* Tr(const SettingsData& d, const char* en, const char* ru) noexcept
        {
            return (d.language == Language::kRussian) ? ru : en;
        }

        void Tip(const char* text)
        {
            if (text && *text && ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", text);
            }
        }

        bool CheckboxT(const char* label, bool* v, const char* tip)
        {
            const bool c = ImGui::Checkbox(label, v);
            Tip(tip);
            return c;
        }

        bool SliderFloatT(const char* label, float* v, float mn, float mx, const char* fmt, const char* tip)
        {
            const bool c = ImGui::SliderFloat(label, v, mn, mx, fmt);
            Tip(tip);
            return c;
        }

        bool SliderIntT(const char* label, int* v, int mn, int mx, const char* tip)
        {
            const bool c = ImGui::SliderInt(label, v, mn, mx);
            Tip(tip);
            return c;
        }

        void ReloadEdit()
        {
            auto& s = State();
            s.edit = Settings::Get().GetSnapshot();
            s.editVersion = Settings::Get().GetVersion();
            s.editLoaded = true;
            s.dirty = false;
        }

        void SyncEditIfExternallyChanged()
        {
            auto& s = State();
            const std::uint64_t curVer = Settings::Get().GetVersion();
            if (!s.editLoaded || s.editVersion != curVer) {
                s.edit = Settings::Get().GetSnapshot();
                s.editVersion = curVer;
                s.editLoaded = true;
            }
        }

        void QueueActionRescan()
        {
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([] {
                    MarkerManager::Get().InvalidateAllCellCaches();
                    NavMeshValidator::Get().Clear();
                    SurfaceScanner::Get().Reset();
                    SetStatus("Rescan queued.");
                });
            }
        }

        void QueueActionClear()
        {
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([] {
                    IdleDirector::Get().Reset(true);
                    MarkerManager::Get().ClearAutoMarkers(true);
                    NavMeshValidator::Get().Clear();
                    SurfaceScanner::Get().Reset();
                    SetStatus("Auto markers cleared (presets kept).");
                });
            }
        }

        void QueueActionModeChanged(SettingsData cfg)
        {
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([cfg] {
                    PresetStore::Get().OnPlacementModeChanged(cfg);
                    SetStatus("Placement mode applied.");
                });
            }
        }

        void QueueActionOpenEditor()
        {
            if (menuFramework) {
                using CloseFn = void (*)();
                if (auto close = reinterpret_cast<CloseFn>(::GetProcAddress(menuFramework, "CloseMainMenu"))) {
                    close();
                }
            }
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([] {
                    Editor::EditorOverlay::Get().SetVisibleFromMainThread(true);
                });
            }
        }

        void QueueActionInvite()
        {
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([] {
                    std::string msg;
                    IdleDirector::Get().InviteNearestIdleNPC(msg);
                    SetStatus(std::move(msg));
                });
            }
        }

        bool Project(const DebugCameraSnap& cam, const RE::NiPoint3& pt, const ImVec2& displaySize, ImVec2& out)
        {
            if (!cam.valid) {
                return false;
            }
            float xOut = 0.0f, yOut = 0.0f, zOut = 0.0f;
            if (!RE::NiCamera::WorldPtToScreenPt3(cam.worldToCam, cam.port, pt, xOut, yOut, zOut, 1e-5f)) {
                return false;
            }
            if (zOut <= 0.0f || zOut > 1.0f) {
                return false;
            }
            out.x = xOut * displaySize.x;
            out.y = (1.0f - yOut) * displaySize.y;
            return true;
        }

        void DrawLine3D(ImDrawList* dl, const DebugCameraSnap& cam, const ImVec2& disp, const RE::NiPoint3& a, const RE::NiPoint3& b, ImU32 col, float thick)
        {
            ImVec2 sa{}, sb{};
            if (Project(cam, a, disp, sa) && Project(cam, b, disp, sb)) {
                ImGui::ImDrawListManager::AddLine(dl, sa, sb, col, thick);
            }
        }

        void DrawText3D(ImDrawList* dl, const DebugCameraSnap& cam, const ImVec2& disp, const RE::NiPoint3& p, ImU32 col, const std::string& text)
        {
            ImVec2 sp{};
            if (Project(cam, p, disp, sp)) {
                ImGui::ImDrawListManager::AddText_Vec2(dl, ImVec2(sp.x + 1.0f, sp.y + 1.0f), PackCol(0, 0, 0, 210), text.c_str(), text.c_str() + text.size());
                ImGui::ImDrawListManager::AddText_Vec2(dl, sp, col, text.c_str(), text.c_str() + text.size());
            }
        }

        void DrawArrow3D(ImDrawList* dl, const DebugCameraSnap& cam, const ImVec2& disp, const RE::NiPoint3& origin, const Math::Vec3& dir, float len, ImU32 col, float thick)
        {
            const Math::Vec3 d = Math::SafeNormalize({ dir.x, dir.y, 0.0f }, { 0.0f, 1.0f, 0.0f });
            const Math::Vec3 side{ -d.y, d.x, 0.0f };
            const Math::Vec3 o = Math::ToVec3(origin);
            const Math::Vec3 tip = o + d * len;
            const Math::Vec3 headL = tip - d * 9.0f + side * 5.0f;
            const Math::Vec3 headR = tip - d * 9.0f - side * 5.0f;
            DrawLine3D(dl, cam, disp, origin, Math::ToNi(tip), col, thick);
            DrawLine3D(dl, cam, disp, Math::ToNi(tip), Math::ToNi(headL), col, thick);
            DrawLine3D(dl, cam, disp, Math::ToNi(tip), Math::ToNi(headR), col, thick);
        }

        void __stdcall RenderDebugOverlayHud()
        {
            if (Editor::EditorOverlay::Get().IsVisible()) {
                return;  // Editor renders its own 3D marker & preview overlay.
            }
            const auto cfg = Settings::Get().GetSnapshot();
            if (!cfg.debugDraw) {
                return;
            }
            auto* dl = ImGui::GetBackgroundDrawList();
            auto* io = ImGui::GetIO();
            if (!dl || !io) {
                return;
            }
            const ImVec2 disp = io->DisplaySize;
            if (disp.x <= 1.0f || disp.y <= 1.0f) {
                return;
            }

            FrameSnapshot snap;
            {
                auto& s = State();
                std::scoped_lock lk(s.snapMutex);
                snap = s.snap;
            }
            if (!snap.cam.valid || snap.cam.hideOverlay) {
                return;
            }

            const float maxDSq = cfg.debugMaxDistance * cfg.debugMaxDistance;

            for (const auto& m : snap.markers) {
                // Switched off because an object is in the way: nobody can use it, so
                // drawing it here says the opposite of the truth. The editor is where
                // a blocked marker is shown, greyed and with the reason.
                if (m.blocked) continue;
                if (m.kind == MarkerKind::kSit && !cfg.debugShowSit) continue;
                if (m.kind == MarkerKind::kWallLean && !cfg.debugShowWall) continue;
                if (m.kind == MarkerKind::kRailLean && !cfg.debugShowRail) continue;

                if (Math::Dist3DSq(Math::ToVec3(m.pos), Math::ToVec3(snap.cam.playerPos)) > maxDSq) {
                    continue;
                }

                const Math::Vec3 n = Math::SafeNormalize({ m.normal.x, m.normal.y, 0.0f }, Math::ForwardFromYaw(m.yaw));
                const Math::Vec3 side{ -n.y, n.x, 0.0f };
                const float thick = m.occupied ? 3.0f : 1.8f;

                ImU32 col = PackCol(80, 235, 220, 220);
                if (m.kind == MarkerKind::kWallLean) col = PackCol(255, 170, 50, 220);
                if (m.kind == MarkerKind::kRailLean) col = PackCol(220, 100, 255, 220);
                if (m.reserved) col = PackCol(255, 230, 140, 240);
                if (m.occupied) col = PackCol(255, 240, 60, 255);

                if (m.kind == MarkerKind::kSit) {
                    const Math::Vec3 top = Math::ToVec3(m.surfacePt);
                    const RE::NiPoint3 c0 = Math::ToNi(top + side * 14.0f + n * 14.0f);
                    const RE::NiPoint3 c1 = Math::ToNi(top - side * 14.0f + n * 14.0f);
                    const RE::NiPoint3 c2 = Math::ToNi(top - side * 14.0f - n * 14.0f);
                    const RE::NiPoint3 c3 = Math::ToNi(top + side * 14.0f - n * 14.0f);
                    DrawLine3D(dl, snap.cam, disp, c0, c1, col, thick);
                    DrawLine3D(dl, snap.cam, disp, c1, c2, col, thick);
                    DrawLine3D(dl, snap.cam, disp, c2, c3, col, thick);
                    DrawLine3D(dl, snap.cam, disp, c3, c0, col, thick);
                    DrawLine3D(dl, snap.cam, disp, m.surfacePt, { m.surfacePt.x, m.surfacePt.y, m.floorZ }, col, 1.4f);
                    if (cfg.debugShowArrows) {
                        DrawArrow3D(dl, snap.cam, disp, m.surfacePt, n, 32.0f, col, thick);
                    }
                    if (cfg.debugShowLabels) {
                        std::string lbl = std::format("{}SIT H={:.0f}", m.isPreset ? "[P] " : "", m.surfaceHeight);
                        if (m.occupied) lbl += std::format(" [{}]", m.occupantName);
                        else if (m.reserved) lbl += std::format(" [-> {}]", m.occupantName);
                        DrawText3D(dl, snap.cam, disp, { m.surfacePt.x, m.surfacePt.y, m.surfacePt.z + 18.0f }, col, lbl);
                    }
                } else if (m.kind == MarkerKind::kWallLean) {
                    const Math::Vec3 sp{ m.surfacePt.x, m.surfacePt.y, m.floorZ };
                    const RE::NiPoint3 b0 = Math::ToNi(sp + side * 16.0f + Math::Vec3{ 0, 0, 15.0f });
                    const RE::NiPoint3 b1 = Math::ToNi(sp - side * 16.0f + Math::Vec3{ 0, 0, 15.0f });
                    const RE::NiPoint3 t0 = Math::ToNi(sp + side * 16.0f + Math::Vec3{ 0, 0, 105.0f });
                    const RE::NiPoint3 t1 = Math::ToNi(sp - side * 16.0f + Math::Vec3{ 0, 0, 105.0f });
                    DrawLine3D(dl, snap.cam, disp, b0, b1, col, thick);
                    DrawLine3D(dl, snap.cam, disp, b1, t1, col, thick);
                    DrawLine3D(dl, snap.cam, disp, t1, t0, col, thick);
                    DrawLine3D(dl, snap.cam, disp, t0, b0, col, thick);
                    ImVec2 sc{};
                    if (Project(snap.cam, { m.pos.x, m.pos.y, m.floorZ + 2.0f }, disp, sc)) {
                        ImGui::ImDrawListManager::AddCircle(dl, sc, m.occupied ? 8.0f : 6.0f, col, 16, thick);
                    }
                    if (cfg.debugShowArrows) {
                        DrawArrow3D(dl, snap.cam, disp, { m.pos.x, m.pos.y, m.floorZ + 55.0f }, n, 34.0f, col, thick);
                    }
                    if (cfg.debugShowLabels) {
                        std::string lbl = m.isPreset ? "[P] WALL" : "WALL";
                        if (m.occupied) lbl += std::format(" [{}]", m.occupantName);
                        else if (m.reserved) lbl += std::format(" [-> {}]", m.occupantName);
                        DrawText3D(dl, snap.cam, disp, { m.pos.x, m.pos.y, m.floorZ + 112.0f }, col, lbl);
                    }
                } else {
                    const Math::Vec3 top = Math::ToVec3(m.surfacePt);
                    const RE::NiPoint3 r0 = Math::ToNi(top + side * 18.0f);
                    const RE::NiPoint3 r1 = Math::ToNi(top - side * 18.0f);
                    DrawLine3D(dl, snap.cam, disp, r0, r1, col, thick + 0.8f);
                    DrawLine3D(dl, snap.cam, disp, m.surfacePt, { m.surfacePt.x, m.surfacePt.y, m.floorZ }, col, 1.3f);
                    ImVec2 sc{};
                    if (Project(snap.cam, { m.pos.x, m.pos.y, m.floorZ + 2.0f }, disp, sc)) {
                        ImGui::ImDrawListManager::AddCircle(dl, sc, m.occupied ? 8.0f : 6.0f, col, 16, thick);
                    }
                    if (cfg.debugShowArrows) {
                        // NPC faces toward the railing (-n)
                        DrawArrow3D(dl, snap.cam, disp, { m.pos.x, m.pos.y, m.floorZ + 50.0f }, -n, 32.0f, col, thick);
                    }
                    if (cfg.debugShowLabels) {
                        std::string lbl = std::format("{}RAIL H={:.0f}", m.isPreset ? "[P] " : "", m.surfaceHeight);
                        if (m.occupied) lbl += std::format(" [{}]", m.occupantName);
                        else if (m.reserved) lbl += std::format(" [-> {}]", m.occupantName);
                        DrawText3D(dl, snap.cam, disp, { m.surfacePt.x, m.surfacePt.y, m.surfacePt.z + 18.0f }, col, lbl);
                    }
                }
            }

            if (cfg.debugShowRejected) {
                const ImU32 rCol = PackCol(255, 70, 70, 200);
                for (const auto& r : snap.rejected) {
                    if (Math::Dist3DSq(Math::ToVec3(r.pos), Math::ToVec3(snap.cam.playerPos)) > maxDSq) {
                        continue;
                    }
                    DrawLine3D(dl, snap.cam, disp, { r.pos.x - 6, r.pos.y, r.pos.z }, { r.pos.x + 6, r.pos.y, r.pos.z }, rCol, 1.2f);
                    DrawLine3D(dl, snap.cam, disp, { r.pos.x, r.pos.y - 6, r.pos.z }, { r.pos.x, r.pos.y + 6, r.pos.z }, rCol, 1.2f);
                    DrawLine3D(dl, snap.cam, disp, { r.pos.x, r.pos.y, r.pos.z - 6 }, { r.pos.x, r.pos.y, r.pos.z + 6 }, rCol, 1.2f);
                    if (cfg.debugShowLabels) {
                        DrawText3D(dl, snap.cam, disp, { r.pos.x, r.pos.y, r.pos.z + 10.0f }, rCol, r.reason);
                    }
                }
            }
        }

        void __stdcall RenderSettingsPage()
        {
            auto& s = State();
            SyncEditIfExternallyChanged();
            auto& d = s.edit;

            FrameSnapshot snap;
            {
                std::scoped_lock lk(s.snapMutex);
                snap = s.snap;
            }

            bool changed = false;
            bool modeChanged = false;
            ImGui::Text("Dynamic Sit & Lean v%.*s", static_cast<int>(Version::STRING.size()), Version::STRING.data());
            ImGui::SameLine();
            ImGui::TextDisabled("| %s: %d | %s: %d | %s: %d",
                Tr(d, "Preset", "Пресет"), snap.presetCount,
                Tr(d, "Auto", "Авто"), snap.autoCount,
                Tr(d, "Occupied", "Занято"), snap.occupiedCount);

            int lang = (d.language == Language::kRussian) ? 1 : 0;
            if (ImGui::Combo(Tr(d, "Language", "Язык"), &lang, "English\0Русский\0")) {
                d.language = (lang == 1) ? Language::kRussian : Language::kEnglish;
                changed = true;
            }

            int pmode = static_cast<int>(d.placementMode);
            if (ImGui::Combo(Tr(d, "Placement mode", "Режим маркеров"), &pmode,
                    d.language == Language::kRussian
                        ? "Гибрид (пресеты + авто)\0Только авто\0Только вручную (пресеты)\0"
                        : "Hybrid (Presets + Auto)\0Auto Only\0Manual Only (Presets)\0")) {
                d.placementMode = static_cast<PlacementMode>(pmode);
                changed = true;
                modeChanged = true;
            }
            if (ImGui::Button(Tr(d, "Open 3D Marker Editor", "Открыть 3D-редактор маркеров"))) {
                QueueActionOpenEditor();
            }
            ImGui::SameLine();
            ImGui::TextDisabled("(%s: %s)", Tr(d, "Hotkey", "Клавиша"), d.editorHotkey.c_str());

            if (ImGui::BeginTabBar("DSL_SettingsTabs")) {
                if (ImGui::BeginTabItem(Tr(d, "General", "Общие"))) {
                    changed |= CheckboxT(Tr(d, "Mod enabled", "Мод включён"), &d.enabled, Tr(d, "Master switch for scanning and directing NPCs", "Главный выключатель сканирования и поведения НПС"));
                    changed |= CheckboxT(Tr(d, "Sit on objects", "Сидение на объектах"), &d.enableSit, Tr(d, "Allow sitting on crates, ledges, barrels, rocks", "Разрешить сидеть на ящиках, уступах, бочках и камнях"));
                    changed |= CheckboxT(Tr(d, "Lean on walls", "Опора на стены"), &d.enableWallLean, Tr(d, "Allow NPCs to lean their back against vertical walls", "Разрешить НПС прислоняться спиной к стенам"));
                    changed |= CheckboxT(Tr(d, "Lean on railings/counters", "Опора на перила/стойки"), &d.enableRailLean, Tr(d, "Allow forward-leaning on waist-high rails and parapets", "Разрешить облокачиваться на перила и невысокие парапеты"));
                    changed |= CheckboxT(Tr(d, "Allow leaning on trees", "Опора на деревья"), &d.allowTreeLean, Tr(d, "Permit WallLean markers on tree trunks", "Разрешить маркеры опоры на стволах деревьев"));
                    changed |= SliderIntT(Tr(d, "Max active markers", "Макс. активных маркеров"), &d.maxActiveMarkers, 4, 256, Tr(d, "Global cap of dynamic markers alive at once", "Глобальный предел одновременно живых маркеров"));
                    changed |= SliderIntT(Tr(d, "Max markers per cell", "Макс. на ячейку"), &d.maxMarkersPerCell, 2, 128, Tr(d, "Per-cell marker limit", "Ограничение числа маркеров в одной ячейке"));
                    changed |= SliderFloatT(Tr(d, "Scan radius", "Радиус сканирования"), &d.scanRadius, 300.0f, 4096.0f, "%.0f", Tr(d, "Distance around the player to probe", "Дистанция поиска поверхностей вокруг игрока"));
                    changed |= SliderFloatT(Tr(d, "Despawn radius", "Радиус выгрузки"), &d.despawnRadius, 500.0f, 8192.0f, "%.0f", Tr(d, "Unoccupied markers beyond this distance are deleted", "Незанятые маркеры дальше этой дистанции удаляются"));
                    changed |= SliderIntT(Tr(d, "Ray budget / frame", "Лимит лучей / кадр"), &d.rayBudgetPerFrame, 4, 128, Tr(d, "Lower = gentler on FPS, higher = faster discovery", "Меньше — бережёт FPS, больше — быстрее находит места"));
                    changed |= SliderFloatT(Tr(d, "Scan interval (s)", "Интервал пополнения (с)"), &d.scanCooldownSec, 0.0f, 5.0f, "%.2f", Tr(d, "Delay between adding new tile probes", "Пауза между добавлением новых тайлов"));
                    changed |= CheckboxT(Tr(d, "Verbose debug log", "Подробный лог"), &d.debugLog, Tr(d, "Log every spawned marker and invitation", "Писать в лог каждый созданный маркер и приглашение"));
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem(Tr(d, "Geometry", "Геометрия"))) {
                    changed |= SliderFloatT(Tr(d, "Min sit height", "Мин. высота сидения"), &d.minSitHeight, 10.0f, 55.0f, "%.0f", Tr(d, "Vanilla chair height is ~34 units", "Ванильный стул примерно 34 единицы"));
                    changed |= SliderFloatT(Tr(d, "Max sit height", "Макс. высота сидения"), &d.maxSitHeight, 18.0f, 70.0f, "%.0f", Tr(d, "Tall ledges above this are rejected", "Более высокие уступы отбрасываются"));
                    changed |= SliderFloatT(Tr(d, "Seat Z offset", "Смещение Z сиденья"), &d.seatZOffset, -20.0f, 20.0f, "%.1f", Tr(d, "Fine vertical tune relative to topZ - 34", "Точная вертикальная подгонка посадки"));
                    changed |= SliderFloatT(Tr(d, "Seat edge inset", "Отступ от края внутрь"), &d.seatEdgeInset, 6.0f, 36.0f, "%.0f", Tr(d, "How far inward from the front edge the seat sits", "Насколько глубоко внутрь объекта ставить точку посадки"));
                    changed |= SliderFloatT(Tr(d, "Max seat slope (deg)", "Макс. уклон сиденья (°)"), &d.maxSeatSlopeDeg, 2.0f, 35.0f, "%.0f", Tr(d, "Steeper surfaces are rejected", "Более крутые поверхности отбрасываются"));
                    changed |= SliderFloatT(Tr(d, "Min headroom", "Мин. высота над сиденьем"), &d.minHeadroom, 50.0f, 150.0f, "%.0f", Tr(d, "Vertical clearance required above seat", "Свободное место над головой сидящего НПС"));
                    changed |= SliderFloatT(Tr(d, "Wall stand offset", "Отступ от стены"), &d.wallStandOffset, 8.0f, 40.0f, "%.0f", Tr(d, "Distance from wall surface to marker center", "Расстояние от стены до точки маркера"));
                    changed |= SliderFloatT(Tr(d, "Rail stand offset", "Отступ от перил"), &d.railStandOffset, 12.0f, 48.0f, "%.0f", Tr(d, "Distance from railing to marker center", "Расстояние от перил до точки маркера"));
                    changed |= SliderFloatT(Tr(d, "Min rail height", "Мин. высота перил"), &d.minRailHeight, 30.0f, 75.0f, "%.0f", Tr(d, "Minimum railing/parapet top height", "Минимальная высота перил или парапета"));
                    changed |= SliderFloatT(Tr(d, "Max rail height", "Макс. высота перил"), &d.maxRailHeight, 40.0f, 105.0f, "%.0f", Tr(d, "Maximum railing/parapet top height", "Максимальная высота перил или парапета"));
                    changed |= SliderFloatT(Tr(d, "Max wall tilt (deg)", "Макс. наклон стены (°)"), &d.maxWallTiltDeg, 2.0f, 30.0f, "%.0f", Tr(d, "Deviation from vertical allowed for walls", "Допустимое отклонение стены от вертикали"));
                    changed |= SliderFloatT(Tr(d, "Passage clearance", "Ширина прохода"), &d.minPassageClearance, 40.0f, 220.0f, "%.0f", Tr(d, "Forward clear space required so leaners do not block halls", "Свободный проход впереди, чтобы НПС не перекрывали коридоры"));
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem(Tr(d, "Filters", "Фильтры"))) {
                    changed |= SliderFloatT(Tr(d, "Min marker spacing", "Мин. дистанция между маркерами"), &d.minMarkerSpacing, 40.0f, 300.0f, "%.0f", Tr(d, "Prevents crowding markers too close together", "Не даёт ставить маркеры вплотную друг к другу"));
                    changed |= SliderFloatT(Tr(d, "Min vanilla FURN distance", "Мин. дистанция до ванильных"), &d.minVanillaMarkerDist, 0.0f, 300.0f, "%.0f", Tr(d, "Avoids duplicating existing chairs/lean markers", "Избегает дублирования существующих стульев и маркеров"));
                    changed |= SliderFloatT(Tr(d, "Min door distance", "Мин. дистанция до дверей"), &d.minDoorDist, 0.0f, 300.0f, "%.0f", Tr(d, "Keeps doors clear for pathing", "Не мешает открытию дверей и проходу НПС"));
                    changed |= CheckboxT(Tr(d, "Require NavMesh reachability", "Требовать доступность NavMesh"), &d.requireNavMesh, Tr(d, "Rejects markers on rooftops, unreachable ledges, or behind fences without NavMesh", "Отсеивает маркеры на крышах, недоступных уступах и за заборами без NavMesh"));
                    ImGui::BeginDisabled(!d.requireNavMesh);
                    changed |= SliderFloatT(Tr(d, "Max NavMesh distance", "Макс. дистанция до NavMesh"), &d.maxNavMeshDist, 16.0f, 200.0f, "%.0f", Tr(d, "Allowed distance from NPC approach/standing point to nearest NavMesh edge", "Допустимое расстояние от точки подхода/стойки НПС до ближайшего края NavMesh"));
                    ImGui::EndDisabled();
                    changed |= CheckboxT(Tr(d, "Allow interiors", "В интерьерах"), &d.allowInteriors, Tr(d, "Generate markers inside interiors", "Создавать маркеры внутри помещений"));
                    changed |= CheckboxT(Tr(d, "Allow exteriors", "На открытом воздухе"), &d.allowExteriors, Tr(d, "Generate markers outdoors", "Создавать маркеры в открытом мире"));
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem(Tr(d, "AI Director", "AI-директор"))) {
                    int mode = static_cast<int>(d.directorMode);
                    if (ImGui::Combo(Tr(d, "Mode", "Режим"), &mode,
                            d.language == Language::kRussian
                                ? "Только нативный Sandbox\0Гибрид (Sandbox + мягкий директор)\0"
                                : "Native Sandbox only\0Hybrid (Sandbox + gentle director)\0")) {
                        d.directorMode = (mode == 0) ? DirectorMode::kNativeSandboxOnly : DirectorMode::kHybridDirector;
                        changed = true;
                    }
                    Tip(Tr(d, "Hybrid gently invites idle NPCs via ActivateRef when native Sandbox hasn't picked a marker", "Гибрид мягко приглашает простаивающих НПС к ближайшему маркеру через ActivateRef"));
                    ImGui::BeginDisabled(d.directorMode == DirectorMode::kNativeSandboxOnly);
                    changed |= SliderFloatT(Tr(d, "Idle delay (s)", "Ожидание простоя (с)"), &d.npcIdleDelaySec, 1.0f, 60.0f, "%.0f", Tr(d, "Seconds an NPC must stand still before being invited", "Сколько секунд НПС должен стоять на месте перед приглашением"));
                    changed |= SliderFloatT(Tr(d, "Director reach", "Радиус поиска НПС"), &d.directorReach, 80.0f, 1200.0f, "%.0f", Tr(d, "Max distance from idle NPC to a free marker", "Макс. дистанция от НПС до свободного маркера"));
                    changed |= SliderFloatT(Tr(d, "Invite chance", "Шанс приглашения"), &d.directorChance, 0.0f, 1.0f, "%.2f", Tr(d, "Probability per idle check", "Вероятность при каждой проверке простоя"));
                    changed |= SliderIntT(Tr(d, "Max directed NPCs", "Макс. ведомых НПС"), &d.maxDirectedNPCs, 1, 32, Tr(d, "Maximum simultaneous director invitations", "Максимум одновременно направленных НПС"));
                    changed |= SliderFloatT(Tr(d, "NPC cooldown (s)", "Кулдаун НПС (с)"), &d.npcCooldownSec, 5.0f, 300.0f, "%.0f", Tr(d, "Cooldown before inviting the same NPC again", "Пауза перед повторным приглашением того же НПС"));
                    changed |= SliderFloatT(Tr(d, "Max stay time (s)", "Макс. длительность (с)"), &d.maxStayDurationSec, 10.0f, 600.0f, "%.0f", Tr(d, "Releases directed NPC back to normal AI after this time", "Возвращает НПС к обычному ИИ по истечении времени"));
                    changed |= CheckboxT(Tr(d, "Allow followers", "Разрешить спутникам"), &d.allowFollowers, Tr(d, "Invite stationary teammates while player stands still", "Приглашать спутников, когда игрок стоит на месте"));
                    changed |= CheckboxT(Tr(d, "Allow guards", "Разрешить страже"), &d.allowGuards, Tr(d, "Invite idling guards to lean/sit nearby", "Приглашать стражников на дежурстве"));
                    ImGui::EndDisabled();

                    // Why idle NPCs are being skipped. Without this the only answer was
                    // in the log, behind bDebugLog - the most common report is "NPCs
                    // ignore the invitation", and these counters say which filter ate them.
                    ImGui::Separator();
                    ImGui::TextUnformatted(Tr(d, "Last 12 s of director activity",
                                                 "Активность директора за последние 12 с"));
                    const auto dg = IdleDirector::Get().GetDiagSnapshot();
                    if (dg.highActors == 0) {
                        ImGui::TextDisabled("%s", Tr(d, "No NPCs in high-process range yet.",
                                                        "В радиусе активного ИИ пока нет НПС."));
                    } else {
                        ImGui::Text("%s: %d   %s: %d   %s: %zu",
                            Tr(d, "NPCs nearby", "НПС рядом"), dg.highActors,
                            Tr(d, "eligible", "подходят"), dg.eligible,
                            Tr(d, "active now", "ведомых"), IdleDirector::Get().GetDirectedCount());
                        ImGui::Text("%s: %d   %s: %d",
                            Tr(d, "invited on the spot", "приглашено на месте"), dg.invited,
                            Tr(d, "sent walking", "отправлено пешком"), dg.guided);
                        ImGui::TextDisabled("%s", Tr(d, "Skipped because:", "Пропущены из-за:"));
                        ImGui::BulletText("%s: %d", Tr(d, "busy with another package", "заняты другим пакетом ИИ"), dg.pkgSkip);
                        ImGui::BulletText("%s: %d", Tr(d, "not idle for other reasons", "не свободны по другим причинам"), dg.otherSkip);
                        ImGui::BulletText("%s: %d", Tr(d, "have not stood still long enough", "ещё не простояли на месте"), dg.notIdleYet);
                        ImGui::BulletText("%s: %d", Tr(d, "on cooldown after a previous visit", "на перезарядке после прошлого раза"), dg.onCooldown);
                        ImGui::BulletText("%s: %d", Tr(d, "limit of directed NPCs reached", "достигнут предел направленных НПС"), dg.atLimit);
                        ImGui::BulletText("%s: %d", Tr(d, "invite failed for another reason", "приглашение не удалось по иной причине"), dg.directFail);
                        ImGui::BulletText("%s: %d", Tr(d, "no free marker within reach", "нет свободного маркера в радиусе"), dg.noMarker);
                        ImGui::BulletText("%s: %d", Tr(d, "marker not in line of sight", "маркер не в прямой видимости"), dg.noLos);
                        ImGui::BulletText("%s: %d", Tr(d, "lost the invite chance roll", "не выпал шанс приглашения"), dg.chanceSkip);
                        if (dg.noMarker > 0 && dg.noMarker >= dg.pkgSkip) {
                            ImGui::TextWrapped("%s", Tr(d,
                                "Mostly 'no free marker': raise Director reach, or check the Debug tab for how many markers exist nearby.",
                                "Чаще всего «нет маркера»: поднимите «Радиус поиска НПС» или посмотрите на вкладке Debug, сколько вообще маркеров рядом."));
                        }
                        if (dg.pkgSkip > 0 && dg.pkgSkip > dg.noMarker) {
                            ImGui::TextWrapped("%s", Tr(d,
                                "Mostly 'busy with another package': those NPCs are running quest or work AI the mod deliberately does not interrupt.",
                                "Чаще всего «заняты пакетом»: у этих НПС квестовое или рабочее поведение, которое мод сознательно не прерывает."));
                        }
                    }
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem(Tr(d, "Editor", "Редактор"))) {
                    changed |= CheckboxT(Tr(d, "Enable RMB free look", "Свободная камера на ПКМ"), &d.editorFreeLook,
                        Tr(d, "Hold right mouse button over the scene to walk and look around", "Удерживайте правую кнопку мыши над сценой для обзора и ходьбы"));
                    changed |= CheckboxT(Tr(d, "Default auto-align to surfaces", "Авто-выравнивание по поверхностям"), &d.editorAutoAlign,
                        Tr(d, "Snap Sit onto seats and Wall/Rail against vertical walls with outward yaw", "Привязывать Sit к сиденьям, а Wall/Rail — к стенам с разворотом наружу"));
                    changed |= CheckboxT(Tr(d, "Default grid snap", "Привязка к сетке"), &d.editorSnap, nullptr);
                    changed |= SliderFloatT(Tr(d, "Editor reach", "Дальность луча редактора"), &d.editorReach, 200.0f, 4000.0f, "%.0f", nullptr);
                    changed |= SliderFloatT(Tr(d, "Grid snap step", "Шаг сетки"), &d.editorGridStep, 1.0f, 128.0f, "%.0f", nullptr);
                    changed |= SliderFloatT(Tr(d, "Rotation snap (deg)", "Шаг поворота (°)"), &d.editorRotStepDeg, 1.0f, 90.0f, "%.0f", nullptr);
                    ImGui::Text("%s: %s (sEditorHotkey in INI)", Tr(d, "Editor hotkey", "Клавиша редактора"), d.editorHotkey.c_str());
                    ImGui::EndTabItem();
                }

                ImGui::EndTabBar();
            }

            if (changed) {
                s.dirty = true;
                Settings::Get().Apply(d);
                s.editVersion = Settings::Get().GetVersion();
                if (modeChanged) {
                    QueueActionModeChanged(Settings::Get().GetSnapshot());
                }
            }

            ImGui::Separator();
            if (ImGui::Button(Tr(d, "Save INI", "Сохранить INI"))) {
                const bool ok = Settings::Get().Save(d);
                s.dirty = false;
                SetStatus(ok ? "Settings saved to DynamicSitAndLean.ini." : "Failed to save INI!");
                ReloadEdit();
            }
            ImGui::SameLine();
            if (ImGui::Button(Tr(d, "Reload INI", "Перезагрузить INI"))) {
                const SettingsData prev = Settings::Get().GetSnapshot();
                Settings::Get().Load();
                ReloadEdit();
                const SettingsData next = Settings::Get().GetSnapshot();
                if (prev.placementMode != next.placementMode) {
                    QueueActionModeChanged(next);
                }
                SetStatus("Reloaded INI.");
            }
            ImGui::SameLine();
            if (ImGui::Button(Tr(d, "Defaults", "По умолчанию"))) {
                const SettingsData prev = d;
                const auto keepLang = d.language;
                d = SettingsData{};
                d.language = keepLang;
                Settings::Get().Apply(d);
                s.editVersion = Settings::Get().GetVersion();
                s.dirty = true;
                if (prev.placementMode != d.placementMode) {
                    QueueActionModeChanged(Settings::Get().GetSnapshot());
                }
                SetStatus("Defaults applied (press Save INI to persist).");
            }
            ImGui::SameLine();
            if (ImGui::Button(Tr(d, "Rescan Now", "Пересканировать"))) {
                QueueActionRescan();
            }
            ImGui::SameLine();
            if (ImGui::Button(Tr(d, "Clear Markers", "Очистить маркеры"))) {
                QueueActionClear();
            }

            if (s.dirty) {
                ImGui::TextDisabled("%s", Tr(d, "Hot-applied (unsaved in INI)", "Применено в памяти (не сохранено в INI)"));
            }
            const auto st = GetStatus();
            if (!st.empty()) {
                ImGui::TextWrapped("%s", st.c_str());
            }
        }

        void __stdcall RenderDebugPage()
        {
            auto& s = State();
            SyncEditIfExternallyChanged();
            auto& d = s.edit;

            FrameSnapshot snap;
            {
                std::scoped_lock lk(s.snapMutex);
                snap = s.snap;
            }

            bool changed = false;
            ImGui::SeparatorText(Tr(d, "3D Debug Visualizer", "3D-визуализатор маркеров"));
            changed |= CheckboxT(Tr(d, "Enable 3D debug overlay", "Показать 3D-оверлей маркеров"), &d.debugDraw, Tr(d, "Draws live world markers via SKSE Menu Framework HUD draw list", "Отрисовывает маркеры в 3D через HUD-слой SKSE Menu Framework"));
            ImGui::BeginDisabled(!d.debugDraw);
            changed |= CheckboxT(Tr(d, "Show SIT markers (cyan)", "Показывать SIT (бирюзовый)"), &d.debugShowSit, nullptr);
            changed |= CheckboxT(Tr(d, "Show WALL lean markers (amber)", "Показывать WALL (оранжевый)"), &d.debugShowWall, nullptr);
            changed |= CheckboxT(Tr(d, "Show RAIL lean markers (magenta)", "Показывать RAIL (пурпурный)"), &d.debugShowRail, nullptr);
            changed |= CheckboxT(Tr(d, "Show labels", "Показывать подписи"), &d.debugShowLabels, nullptr);
            changed |= CheckboxT(Tr(d, "Show facing arrows", "Показывать стрелки направления"), &d.debugShowArrows, nullptr);
            changed |= CheckboxT(Tr(d, "Show rejected probes (red)", "Показывать отклонённые пробы (красный)"), &d.debugShowRejected, Tr(d, "Captures recently rejected geometry probes", "Показывает причины отказа при сканировании"));
            changed |= SliderFloatT(Tr(d, "Max draw distance", "Макс. дистанция отрисовки"), &d.debugMaxDistance, 250.0f, 5000.0f, "%.0f", nullptr);
            ImGui::EndDisabled();

            if (changed) {
                s.dirty = true;
                Settings::Get().Apply(d);
                s.editVersion = Settings::Get().GetVersion();
            }

            ImGui::SeparatorText(Tr(d, "Actions", "Действия"));
            if (ImGui::Button(Tr(d, "Rescan Now", "Пересканировать"))) {
                QueueActionRescan();
            }
            ImGui::SameLine();
            if (ImGui::Button(Tr(d, "Clear All Markers", "Удалить все маркеры"))) {
                QueueActionClear();
            }
            ImGui::SameLine();
            if (ImGui::Button(Tr(d, "Invite Nearest Idle NPC", "Пригласить ближайшего НПС"))) {
                QueueActionInvite();
            }
            const auto st = GetStatus();
            if (!st.empty()) {
                ImGui::TextWrapped("%s", st.c_str());
            }

            ImGui::SeparatorText(Tr(d, "Telemetry", "Телеметрия"));
            ImGui::Text("%s: %s", Tr(d, "Cell", "Ячейка"), snap.cellName.c_str());
            ImGui::Text("%s: %.2f ms | %s: %zu | %s: %zu",
                Tr(d, "Last scan", "Последний скан"), snap.lastScanMs,
                Tr(d, "Pending probes", "В очереди"), snap.pendingProbes,
                Tr(d, "Scanned tiles", "Тайлов"), snap.scannedTiles);
            ImGui::Text("%s: %d | %s: %d | SIT: %d | WALL: %d | RAIL: %d | %s: %d | %s: %zu",
                Tr(d, "Preset", "Пресет"), snap.presetCount,
                Tr(d, "Auto", "Авто"), snap.autoCount,
                snap.sitCount, snap.wallCount, snap.railCount,
                Tr(d, "Occupied", "Занято"), snap.occupiedCount,
                Tr(d, "Directed", "Ведомых"), snap.directedCount);

            if (snap.occupiedCount > 0) {
                ImGui::SeparatorText(Tr(d, "Occupied Markers", "Занятые маркеры"));
                for (const auto& m : snap.markers) {
                    if (!m.occupied) continue;
                    ImGui::Text("0x%08X  %s  ->  %s",
                        m.refID,
                        m.kind == MarkerKind::kSit ? "SIT" : (m.kind == MarkerKind::kWallLean ? "WALL" : "RAIL"),
                        m.occupantName.c_str());
                }
            }

            if (!snap.rejectCounts.empty()) {
                ImGui::SeparatorText(Tr(d, "Rejection Breakdown", "Причины отклонения проб"));
                std::vector<std::pair<std::string, int>> sorted(snap.rejectCounts.begin(), snap.rejectCounts.end());
                std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
                if (ImGui::BeginTable("DSL_RejectTable", 2)) {
                    ImGui::TableSetupColumn(Tr(d, "Reason", "Причина"));
                    ImGui::TableSetupColumn(Tr(d, "Count", "Кол-во"));
                    for (std::size_t i = 0; i < sorted.size() && i < 12; ++i) {
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(sorted[i].first.c_str());
                        ImGui::TableNextColumn();
                        ImGui::Text("%d", sorted[i].second);
                    }
                    ImGui::EndTable();
                }
            }
        }
    }

    void PublishSnapshot(float dtSec, const SettingsData& cfg)
    {
        auto& s = State();
        s.telemetryTimer += dtSec;

        // A marker generation bump may only *accelerate* a rebuild, never bypass the floor
        // interval: the scanner bumps the generation almost every frame while it is placing
        // or evicting markers, which used to make the full snapshot rebuild per frame.
        const std::uint64_t curGen = MarkerManager::Get().GetGeneration();
        const float minInterval = cfg.debugDraw ? 0.10f : 0.25f;
        const float maxInterval = cfg.debugDraw ? 0.20f : 1.00f;
        const bool needFull =
            s.telemetryTimer >= minInterval &&
            (curGen != s.lastMarkerGen || s.telemetryTimer >= maxInterval);

        if (!cfg.debugDraw && !needFull) {
            return;
        }

        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* ui = RE::UI::GetSingleton();

        DebugCameraSnap camSnap{};
        if (player) {
            camSnap.playerPos = player->GetPosition();
        }
        camSnap.hideOverlay = ui && (
            ui->IsMenuOpen(RE::MainMenu::MENU_NAME) ||
            ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME) ||
            ui->IsMenuOpen(RE::FaderMenu::MENU_NAME) ||
            ui->IsMenuOpen(RE::MapMenu::MENU_NAME));
        if (auto* cam = RE::Main::WorldRootCamera()) {
            std::memcpy(camSnap.worldToCam, cam->GetRuntimeData().worldToCam, sizeof(camSnap.worldToCam));
            camSnap.port = cam->GetRuntimeData2().port;
            camSnap.valid = true;
        }

        if (!needFull) {
            std::scoped_lock lk(s.snapMutex);
            s.snap.cam = camSnap;
            return;
        }

        s.telemetryTimer = 0.0f;
        s.lastMarkerGen = curGen;

        FrameSnapshot next{};
        next.cam = camSnap;
        if (player) {
            if (auto* cell = player->GetParentCell()) {
                const char* nm = cell->GetName();
                next.cellName = (nm && *nm) ? nm : std::format("0x{:08X}", cell->GetFormID());
            }
        }

        const auto markers = MarkerManager::Get().GetSnapshot();
        next.markers.reserve(markers.size());
        for (const auto& m : markers) {
            DebugMarkerSnap dm{};
            dm.refID = m.refID;
            dm.kind = m.kind;
            dm.pos = m.pos;
            dm.surfacePt = m.surfacePt;
            dm.normal = m.normal;
            dm.yaw = m.yaw;
            dm.surfaceHeight = m.surfaceHeight;
            dm.floorZ = m.floorZ;
            dm.occupied = static_cast<bool>(m.occupiedBy);
            dm.blocked = m.blocked;
            dm.reserved = !dm.occupied && static_cast<bool>(m.reservedBy);
            dm.isPreset = (m.source == MarkerSource::kPreset);
            dm.occupantName = dm.occupied ? m.occupantName : m.reservedName;
            if (dm.kind == MarkerKind::kSit) ++next.sitCount;
            else if (dm.kind == MarkerKind::kWallLean) ++next.wallCount;
            else ++next.railCount;
            if (dm.isPreset) ++next.presetCount;
            else ++next.autoCount;
            if (dm.occupied) ++next.occupiedCount;
            next.markers.push_back(std::move(dm));
        }

        if (cfg.debugDraw && cfg.debugShowRejected) {
            const auto rejs = SurfaceScanner::Get().GetRejectedSnapshot();
            next.rejected.reserve(rejs.size());
            for (const auto& r : rejs) {
                next.rejected.push_back({ r.kind, r.pos, r.reason ? r.reason : "" });
            }
        }

        const auto stats = SurfaceScanner::Get().GetStatsSnapshot();
        next.lastScanMs = stats.lastScanMs;
        next.pendingProbes = stats.pendingProbes;
        next.scannedTiles = stats.scannedTiles;
        next.rejectCounts = stats.rejectCounts;
        next.directedCount = IdleDirector::Get().GetDirectedCount();

        std::scoped_lock lk(s.snapMutex);
        s.snap = std::move(next);
    }

    void ClearSnapshot()
    {
        auto& s = State();
        s.telemetryTimer = 0.25f;
        s.lastMarkerGen = 0;
        std::scoped_lock lk(s.snapMutex);
        s.snap = FrameSnapshot{};
    }

    bool RegisterMenuFramework()
    {
        auto& s = State();
        if (s.registered) {
            return true;
        }
        menuFramework = ::GetModuleHandleW(L"SKSEMenuFramework");
        if (!menuFramework) {
            logger::info("[UI] SKSEMenuFramework.dll not loaded; running INI-only mode");
            return false;
        }

        SKSEMenuFramework::SetSection("Dynamic Sit & Lean");
        SKSEMenuFramework::AddSectionItem("Settings", RenderSettingsPage);
        SKSEMenuFramework::AddSectionItem("Debug & Visualizer", RenderDebugPage);

        if (auto regHud = reinterpret_cast<RegisterHudElementFn>(::GetProcAddress(menuFramework, "RegisterHudElement"))) {
            s.hudId = regHud(RenderDebugOverlayHud);
            s.hudRegistered = true;
            logger::info("[UI] Registered 3D debug HUD element (id={})", s.hudId);
        } else {
            logger::warn("[UI] RegisterHudElement export not found; 3D debug overlay unavailable");
        }

        s.registered = true;
        logger::info("[UI] Registered 'Dynamic Sit & Lean' in SKSE Menu Framework");
        return true;
    }

}
