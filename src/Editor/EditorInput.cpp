#include "PCH.h"
#include "Editor/EditorInput.h"

#include "Core/Settings.h"
#include "Editor/EditorOverlay.h"

namespace DynamicSitAndLean::Editor
{
    EditorInput& EditorInput::Get()
    {
        static EditorInput instance;
        return instance;
    }

    void EditorInput::Install()
    {
        if (installed_) {
            return;
        }
        REL::Relocation<std::uintptr_t> target{ RELOCATION_ID(67315, 68617) };
        const std::uintptr_t site = target.address() + REL::Relocate(0x7B, 0x7B);
        if (*reinterpret_cast<const std::uint8_t*>(site) != 0xE8) {
            logger::error(
                "[EditorInput] ProcessInputQueue call site 0x{:X} is not a CALL (0x{:02X}); editor hotkey disabled",
                site, *reinterpret_cast<const std::uint8_t*>(site));
            return;
        }
        ProcessInputQueueHook::orig = SKSE::GetTrampoline().write_call<5>(site, ProcessInputQueueHook::thunk);
        installed_ = true;
        const auto hk = Settings::Get().GetSnapshot().editorHotkey;
        logger::info("[EditorInput] Installed ProcessInputQueue hook (SE 67315+0x7B / AE 68617+0x7B, hotkey={})", hk);
    }

    void EditorInput::ProcessInputQueueHook::thunk(
        RE::BSTEventSource<RE::InputEvent*>* dispatcher,
        RE::InputEvent* const* events)
    {
        if (!events) {
            orig(dispatcher, events);
            return;
        }

        auto& overlay = EditorOverlay::Get();
        const bool visible = overlay.IsVisible();

        auto* ui = RE::UI::GetSingleton();
        const bool inMenu = ui && (
            ui->IsApplicationMenuOpen() ||
            ui->IsItemMenuOpen() ||
            ui->IsModalMenuOpen() ||
            ui->GameIsPaused() ||
            ui->IsMenuOpen(RE::Console::MENU_NAME) ||
            ui->IsMenuOpen(RE::MainMenu::MENU_NAME) ||
            ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME));

        if (inMenu && !visible) {
            orig(dispatcher, events);
            return;
        }

        const auto cfg = Settings::Get().GetSnapshot();
        const std::uint32_t toggleCode = ResolveEditorHotkeyCode(cfg.editorHotkey);

        RE::InputEvent* first = *events;
        RE::InputEvent* last = *events;
        std::size_t keptCount = 0;

        for (auto* cur = *events; cur != nullptr; cur = cur->next) {
            bool suppress = false;

            if (auto* btn = cur->AsButtonEvent()) {
                const auto dev = btn->GetDevice();
                const auto code = btn->GetIDCode();

                if (dev == RE::INPUT_DEVICE::kKeyboard && btn->IsDown() && code == toggleCode) {
                    // ProcessInputQueue runs on the main thread, so control lock toggles are safe here.
                    overlay.ToggleFromMainThread();
                    suppress = true;
                } else if (visible && dev == RE::INPUT_DEVICE::kMouse &&
                           code == RE::BSWin32MouseDevice::Key::kRightButton) {
                    if (btn->IsDown() && !overlay.IsMouseOverUi() && cfg.editorFreeLook) {
                        overlay.SetFreeLookFromMainThread(true);
                    } else if (btn->IsUp()) {
                        overlay.SetFreeLookFromMainThread(false);
                    }
                    suppress = true;
                } else if (visible && dev == RE::INPUT_DEVICE::kMouse && btn->IsDown() && !overlay.IsFreeLook()) {
                    if (code == RE::BSWin32MouseDevice::Key::kWheelUp) {
                        overlay.AddMouseWheel(1.0f);
                    } else if (code == RE::BSWin32MouseDevice::Key::kWheelDown) {
                        overlay.AddMouseWheel(-1.0f);
                    }
                }
            }

            if (visible && !overlay.IsFreeLook()) {
                suppress = true;
            }

            if (suppress) {
                if (cur != last) {
                    last->next = cur->next;
                } else {
                    last = cur->next;
                    first = cur->next;
                }
            } else {
                last = cur;
                ++keptCount;
            }
        }

        if (keptCount == 0) {
            constexpr RE::InputEvent* const empty[] = { nullptr };
            orig(dispatcher, empty);
        } else {
            RE::InputEvent* const out[] = { first };
            orig(dispatcher, out);
        }
    }
}
