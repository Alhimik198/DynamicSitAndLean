#pragma once

namespace DynamicSitAndLean::Editor
{
    // Header stays ImGui-free so it can be included safely by main.cpp, Hooks.cpp,
    // EditorInput.cpp and MenuAndDebugUI.cpp alongside SKSEMenuFramework.h.
    class EditorOverlay
    {
    public:
        static EditorOverlay& Get();

        // Hook Renderer::End+0x9 during SKSEPluginLoad (before other plugins' kDataLoaded).
        void Install();
        void Activate();

        bool IsVisible() const noexcept { return visible_.load(std::memory_order_acquire); }
        bool IsFreeLook() const noexcept { return freeLook_.load(std::memory_order_acquire); }
        bool IsMouseOverUi() const noexcept { return mouseOverUi_.load(std::memory_order_acquire); }

        // Main-thread control entry points (also called from EditorInput).
        void ToggleFromMainThread();
        void SetVisibleFromMainThread(bool visible);
        void SetFreeLookFromMainThread(bool on);
        void ResetOnGameLoad();
        void ProcessPendingMainThreadActions();

        // Thread-safe wheel accumulation from DirectInput hook -> render thread.
        void AddMouseWheel(float delta);

    private:
        EditorOverlay() = default;

        struct EndFrameHook
        {
            static void thunk(std::uint32_t windowID);
            static inline REL::Relocation<decltype(thunk)> orig;
        };

        static LRESULT CALLBACK WndProcHook(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

        bool InitImGui();
        void RenderFrame();
        void LockGameControls(bool lock);

        static inline WNDPROC origWndProc_{ nullptr };

        bool              hookInstalled_{ false };
        std::atomic<bool> active_{ false };
        bool              imguiInitialized_{ false };
        int               imguiInitFailures_{ 0 };
        void*             imguiContext_{ nullptr };  // ImGuiContext* opaque here

        std::atomic<bool>  visible_{ false };
        std::atomic<bool>  freeLook_{ false };
        std::atomic<bool>  mouseOverUi_{ false };
        std::atomic<bool>  pendingClose_{ false };
        std::atomic<bool>  pendingClearFreeLook_{ false };
        std::atomic<bool>  hideForMenu_{ false };
        std::atomic<float> pendingWheel_{ 0.0f };
        std::uint32_t      disabledControlFlags_{ 0 };

        HWND  hwnd_{ nullptr };
        void* device_{ nullptr };   // ID3D11Device*
        void* context_{ nullptr };  // ID3D11DeviceContext*
    };
}
