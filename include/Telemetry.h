#pragma once

#include "Core/Settings.h"

namespace DynamicSitAndLean
{
    // Read-only window into the plugin for an external test harness (SPF / ctypes).
    //
    // The exported functions are called from a foreign thread, so they must never
    // touch game objects. Everything game-side happens here on the main thread:
    // Tick() builds a JSON snapshot into a buffer guarded by a mutex, and the
    // exports only copy that buffer out or push a command into a queue that Tick()
    // drains. Nothing in this file takes part in marker placement.
    class Telemetry
    {
    public:
        static Telemetry& Get();

        // Main thread, once per frame: drains queued commands, then refreshes the
        // JSON snapshot if enough time has passed.
        void Tick(float dtSec, const SettingsData& cfg);

        // Any thread: copies the latest snapshot. Returns the length the buffer
        // needs, excluding the terminating NUL; writes nothing when it does not fit.
        int CopyJson(char* buf, int size) const;

        // Any thread: queue work for the next Tick().
        void QueueRescan();
        void QueueUseMarker(int index, std::uint32_t npcFormID);
        void QueueSetOption(std::string name, float value);

    private:
        Telemetry() = default;

        struct Command
        {
            enum class Kind : std::uint8_t
            {
                kRescan,
                kUseMarker,
                kSetOption
            };

            Kind          kind{ Kind::kRescan };
            int           index{ 0 };
            std::uint32_t formID{ 0 };
            std::string   name;
            float         value{ 0.0f };
        };

        void RunCommand(const Command& cmd, const SettingsData& cfg);
        void RebuildJson(const SettingsData& cfg);

        mutable std::mutex   jsonMutex_;
        std::string          json_{ "{\"ready\":false}" };

        std::mutex           queueMutex_;
        std::vector<Command> queue_;

        // Marker order as of the last snapshot, so DSL_UseMarker(index) refers to
        // what the caller actually read instead of a list that has since shifted.
        std::vector<RE::FormID> indexToRefID_;

        std::mutex   lastUseMutex_;
        std::string  lastUse_{ "none" };

        float        refreshTimer_{ 0.0f };
        std::uint64_t snapshotCounter_{ 0 };
    };
}
