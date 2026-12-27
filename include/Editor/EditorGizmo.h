#pragma once

#include "Editor/EditorMode.h"
#include "World/PresetData.h"

#define IMGUI_DEFINE_MATH_OPERATORS
#include <imgui.h>

namespace DynamicSitAndLean::Editor
{
    class EditorGizmo
    {
    public:
        static EditorGizmo& Get();

        void ResetDrag();
        void ProcessPendingReset();
        bool IsDragging() const noexcept { return dragging_ && !resetRequested_.load(std::memory_order_acquire); }

        // Returns true if the gizmo captured mouse hover or active drag.
        bool RenderAndHandleInput(
            const PresetEntry& selected,
            EditorTool tool,
            const SettingsData& cfg,
            bool snapEnabled,
            float viewW,
            float viewH,
            bool canInteract);

        // Exposed so overlay draws the live dragged marker pose immediately.
        bool GetLivePose(const std::string& id, PresetEntry& out) const;

    private:
        enum class Handle
        {
            kNone = 0,
            kAxisX,
            kAxisY,
            kAxisZ,
            kPlaneXY,
            kScreenFree,
            kRingZ
        };

        EditorGizmo() = default;
        void ClearDragState();
        void DispatchLiveUpdate(const PresetEntry& entry, bool force);

        bool               dragging_{ false };
        Handle             activeHandle_{ Handle::kNone };
        Handle             hoveredHandle_{ Handle::kNone };
        std::string        dragId_;
        PresetEntry        dragStart_{};
        PresetEntry        dragCurrent_{};
        ImVec2             dragStartMouse_{};
        ImVec2             dragOrigin2D_{};
        ImVec2             dragAxisScreen_{};
        ImVec2             dragBasisX2D_{};
        ImVec2             dragBasisY2D_{};
        RE::NiPoint3       dragAxisWorld_{};
        RE::NiPoint3       dragCamRight_{};
        RE::NiPoint3       dragCamUp_{};
        float              dragArmLen_{ 60.0f };
        float              dragPxPerUnit_{ 1.0f };
        float              dragPrevAngle_{ 0.0f };
        float              dragAccumYawDeg_{ 0.0f };
        bool               dragDirty_{ false };
        std::atomic<bool>  taskPending_{ false };
        std::atomic<bool>  resetRequested_{ false };
    };
}
