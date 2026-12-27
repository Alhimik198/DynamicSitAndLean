#pragma once

namespace DynamicSitAndLean
{
    struct SettingsData;
}

namespace DynamicSitAndLean::UI
{
    // Call at kPostLoad (SKSEMenuFramework.dll is guaranteed to be loaded by then).
    bool RegisterMenuFramework();

    // Call on the main thread each game update (even when paused in menus).
    void PublishSnapshot(float dtSec, const SettingsData& cfg);

    // Clear cached UI/overlay snapshot on game load or revert.
    void ClearSnapshot();

    // Cleanly unregister HUD callback if needed.
}
