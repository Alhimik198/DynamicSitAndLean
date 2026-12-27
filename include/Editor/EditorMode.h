#pragma once

#include "Core/Settings.h"
#include "World/PresetData.h"

namespace DynamicSitAndLean::Editor
{
    enum class EditorTool : int
    {
        kPlace = 0,
        kSelectMove = 1,
        kSelectRotate = 2
    };

    struct EditorParams
    {
        EditorTool tool{ EditorTool::kPlace };
        MarkerKind activeKind{ MarkerKind::kSit };
        float      yawOffsetDeg{ 0.0f };
        float      lift{ 0.0f };
        float      reach{ 1200.0f };
        bool       autoAlign{ true };
        bool       snap{ false };
        bool       pinned{ false };
        RE::NiPoint3 anchorPos{};
        RE::NiPoint3 anchorSurfacePt{};
        RE::NiPoint3 anchorNormal{ 0.0f, 1.0f, 0.0f };
        float        anchorFloorZ{ 0.0f };
        float        anchorYawRad{ 0.0f };
        bool         anchorOnSurface{ false };
        RE::NiPoint3 nudgeOffset{};
    };

    struct EditorSnapshot
    {
        EditorParams params{};
        bool         hasPose{ false };
        bool         onSurface{ false };
        bool         onNavMesh{ false };
        float        navMeshDist{ 0.0f };
        RE::NiPoint3 pos{};
        RE::NiPoint3 surfacePt{};
        RE::NiPoint3 normal{ 0.0f, 1.0f, 0.0f };
        float        floorZ{ 0.0f };
        float        yawRad{ 0.0f };
        RE::NiPoint3 viewFwd{ 0.0f, 1.0f, 0.0f };

        std::string hoveredPresetId;
        std::string selectedPresetId;
        // The marker under the cursor whatever its source, so an auto-generated one
        // can be reported instead of the cursor silently hitting nothing.
        RE::FormID  hoveredMarkerID{ 0 };
        bool        hoveredIsAuto{ false };
        std::string locationName;
        std::string locationKey;
        bool        isInterior{ false };
        bool        unsaved{ false };
        bool        canUndo{ false };
        bool        canRedo{ false };
        int         presetCountHere{ 0 };
        int         autoCountHere{ 0 };

        std::vector<PresetEntry> locationEntries;
    };

    struct EditorToast
    {
        std::string   text;
        std::uint64_t expiresMs{ 0 };
    };

    class EditorMode
    {
    public:
        static EditorMode& Get();

        // Pure camera-ray helper matching Krypton::ReferenceScanner::ScreenPointToWorldRay.
        static bool ScreenPointToWorldRay(
            float mouseX,
            float mouseY,
            float viewW,
            float viewH,
            RE::NiPoint3& outOrigin,
            RE::NiPoint3& outDir);

        void Reset();
        void SyncFromSettings(const SettingsData& cfg);

        EditorParams   GetParams() const;
        EditorSnapshot GetSnapshot() const;
        EditorToast    GetToast() const;
        void           Notify(std::string text, std::uint64_t durationMs = 2600);

        // Thread-safe parameter edits (UI / render thread)
        void SetTool(EditorTool tool);
        void SetKind(MarkerKind kind);
        void SetAutoAlign(bool on);
        void SetSnap(bool on);
        void SetReach(float reach);
        void AdjustWheel(float delta, bool shift, bool alt, bool ctrl, const SettingsData& cfg);
        void SetPinned(bool pin);
        void ResetPose();
        void SelectPreset(const std::string& id);

        // Queues main-thread actions cleanly from render thread.
        void QueueRefreshSnapshot();
        void QueueCursorTick(float mx, float my, float vw, float vh);
        void QueuePlaceCurrent();
        void QueueSelectAtCursor(float mx, float my, float vw, float vh);
        void QueueNudge(float forward, float right, float up);
        void QueueDropToFloor();
        void QueueDeleteHoveredOrSelected();
        void QueueUpdateSelected(MarkerKind kind, const RE::NiPoint3& pos, float yawDeg, float floorZ, bool recordUndo);
        void QueueRecordUndoStep(const std::string& id, const PresetEntry& before, const PresetEntry& after);
        void QueueCaptureAutoMarkers();
        void QueueClearLocationPreset();
        void QueueSavePreset();
        void QueueUndo();
        void QueueRedo();
        void QueueInviteNpc();
        void QueueModeChange(PlacementMode mode);

    private:
        EditorMode() = default;

        void TickCursorMainThread(float mx, float my, float vw, float vh);
        void RefreshLocationSnapshotLocked(RE::TESObjectCELL* cell);
        void RefreshCurrentLocationMainThread();
        void PlaceCurrentMainThread();
        void DropToFloorMainThread();
        void NudgeMainThread(float forward, float right, float up);

        std::atomic<bool> tickPending_{ false };

        mutable std::mutex mutex_;
        EditorParams       params_{};
        EditorSnapshot     snap_{};

        mutable std::mutex toastMutex_;
        EditorToast        toast_{};
    };
}
