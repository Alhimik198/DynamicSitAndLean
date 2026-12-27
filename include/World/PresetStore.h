#pragma once

#include "Core/Settings.h"
#include "World/PresetData.h"

namespace DynamicSitAndLean
{
    class PresetStore
    {
    public:
        static constexpr std::uint32_t kRecordType = 'PRST';
        static constexpr std::uint32_t kRecordVersion = 1;

        static PresetStore& Get();

        static std::filesystem::path GetPresetsDirectory();
        static std::string           FormatFormSpec(const RE::TESForm* form);
        static RE::FormID            ResolveFormSpec(std::string_view spec);
        static std::string           DescribeCell(
            RE::TESObjectCELL* cell,
            std::string& outCellSpec,
            std::string& outWorldSpec,
            std::int32_t& outCellX,
            std::int32_t& outCellY);

        // Lifecycle
        void LoadAllFromDisk();
        void OnSave(SKSE::SerializationInterface* intfc);
        void OnLoad(SKSE::SerializationInterface* intfc, std::uint32_t version, std::uint32_t length);
        void OnRevert();
        void OnPostLoadGame(const SettingsData& cfg);

        void SyncCell(RE::TESObjectCELL* cell, const SettingsData& cfg);
        void SyncAllAttachedCells(const SettingsData& cfg);
        void OnPlacementModeChanged(const SettingsData& cfg);

        // Editing API (main thread)
        std::string AddEntry(PresetEntry entry, RE::TESObjectCELL* targetCell, bool recordUndo = true);
        bool        UpdateEntry(
            const std::string& id,
            MarkerKind kind,
            const RE::NiPoint3& pos,
            float yawDeg,
            float floorZ,
            RE::TESObjectCELL* targetCell,
            bool recordUndo = true);
        // Used when finishing a live gizmo drag so the whole drag commits as one Undo entry.
        void        RecordPoseUndoStep(const std::string& id, const PresetEntry& before, const PresetEntry& after);
        bool        RemoveEntry(const std::string& id, bool recordUndo = true);
        std::size_t CaptureAutoMarkersInCell(RE::TESObjectCELL* cell);

        // Turns one auto-generated marker into an editable preset in place, leaving
        // every other marker in the cell - and the cell's auto-scanning - untouched.
        // Returns the new entry id, or an empty string if the marker was not ours.
        std::string AdoptAutoMarker(RE::TESObjectCELL* cell, RE::FormID autoRefID);
        std::size_t ClearEntriesInCell(RE::TESObjectCELL* cell);

        bool Undo();
        bool Redo();
        bool SaveAll(std::string* outMessage = nullptr);

        // Writes pending edits to disk shortly after the last change, so the user
        // never has to press Save. Debounced because SaveAll rewrites every preset
        // file of the session, which is too much to do on each edit.
        void AutoSaveTick(float dtSec);

        // Thread-safe read snapshots
        bool                       CanUndo() const;
        bool                       CanRedo() const;
        bool                       HasUnsavedChanges() const;
        std::optional<PresetEntry> GetEntry(const std::string& id) const;
        std::vector<PresetEntry>   GetEntriesForLocation(std::string_view locKey) const;
        std::size_t                GetTotalCount() const;
        std::uint64_t              GetGeneration() const noexcept { return generation_.load(std::memory_order_relaxed); }

    private:
        struct UndoOp
        {
            std::vector<PresetEntry> before;
            std::vector<PresetEntry> after;
        };

        PresetStore() = default;

        float         autoSaveTimer_{ 0.0f };
        std::uint64_t autoSaveSeenGen_{ 0 };

        static std::string GenerateEntryId();
        static bool        CellMatchesEntry(const PresetEntry& e, RE::TESObjectCELL* cell) noexcept;
        void               ResolveEntryLocked(PresetEntry& e) const;
        void               PushUndoLocked(UndoOp op);
        void               ApplySnapshotDiff(const std::vector<PresetEntry>& fromList, const std::vector<PresetEntry>& toList);
        RE::TESObjectCELL* FindAttachedCellForEntry(const PresetEntry& e) const;

        mutable std::mutex                          mutex_;
        std::vector<PresetEntry>                    saved_;
        std::vector<PresetEntry>                    working_;
        std::unordered_map<std::string, RE::FormID> coSaveRefs_;
        std::vector<UndoOp>                         undoStack_;
        std::vector<UndoOp>                         redoStack_;
        std::atomic<std::uint64_t>                  generation_{ 1 };
    };
}
