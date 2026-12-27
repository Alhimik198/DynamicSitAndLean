#pragma once

namespace DynamicSitAndLean::Editor
{
    class EditorInput
    {
    public:
        static EditorInput& Get();

        // Install on kPostPostLoad (matches Krypton::HotkeyManager).
        void Install();
        bool IsInstalled() const noexcept { return installed_; }

    private:
        EditorInput() = default;

        struct ProcessInputQueueHook
        {
            static void thunk(
                RE::BSTEventSource<RE::InputEvent*>* dispatcher,
                RE::InputEvent* const* events);
            static inline REL::Relocation<decltype(thunk)> orig;
        };

        bool installed_{ false };
    };
}
