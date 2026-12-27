#pragma once

namespace DynamicSitAndLean::Hooks
{
    void Install();
    void RegisterCellSinks();
    void NotifyGameLoaded();
    void SetGameLoading(bool loading);
}
