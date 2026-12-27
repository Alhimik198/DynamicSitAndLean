#include "PCH.h"
#include "Hooks.h"

#include "AI/IdleDirector.h"
#include "Core/Settings.h"
#include "Editor/EditorOverlay.h"
#include "Physics/SurfaceScanner.h"
#include "UI/MenuAndDebugUI.h"
#include "World/MarkerManager.h"
#include "World/NavMeshValidator.h"
#include "Telemetry.h"
#include "World/PresetStore.h"
#include "World/WaterQuery.h"

namespace DynamicSitAndLean::Hooks
{
    namespace
    {
        std::atomic<bool>              g_hooksInstalled{ false };
        std::atomic<bool>              g_sinksRegistered{ false };
        std::atomic<bool>              g_isLoading{ false };
        std::atomic<bool>              g_postLoadReset{ true };
        float                          g_postLoadGraceSec = 0.0f;
        bool                           g_loggedFirstWorldTick = false;
        std::mutex                     g_cellEventsMutex;
        std::unordered_set<RE::FormID> g_pendingInvalidateCells;
        // Detach needs the cell's world-space coordinates, captured while the cell is still
        // valid in the sink, so the main thread can purge the tiles it covered.
        std::unordered_map<RE::FormID, CellDetachInfo> g_pendingDetachedCells;

        void ClearPendingCellEvents()
        {
            std::scoped_lock lk(g_cellEventsMutex);
            g_pendingInvalidateCells.clear();
            g_pendingDetachedCells.clear();
        }

        void DrainPendingCellEvents(const SettingsData& cfg)
        {
            std::unordered_map<RE::FormID, CellDetachInfo> detached;
            std::unordered_set<RE::FormID>                 invalidated;
            {
                std::scoped_lock lk(g_cellEventsMutex);
                if (g_pendingDetachedCells.empty() && g_pendingInvalidateCells.empty()) {
                    return;
                }
                detached.swap(g_pendingDetachedCells);
                invalidated.swap(g_pendingInvalidateCells);
            }
            for (const auto& [cid, info] : detached) {
                SurfaceScanner::Get().OnCellDetached(info);
                MarkerManager::Get().OnCellDetached(cid);
                NavMeshValidator::Get().InvalidateCell(cid);
            }
            for (const RE::FormID cid : invalidated) {
                if (!detached.contains(cid)) {
                    MarkerManager::Get().InvalidateCellCache(cid);
                    NavMeshValidator::Get().InvalidateCell(cid);
                    NavMeshValidator::Get().EnqueuePrewarm(cid);
                    if (auto* cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(cid); cell && cell->IsAttached()) {
                        PresetStore::Get().SyncCell(cell, cfg);
                    }
                }
            }
        }

        struct MainUpdateHook
        {
            static void thunk()
            {
                func();

                static auto last = std::chrono::steady_clock::now();
                const auto now = std::chrono::steady_clock::now();
                const float dt = std::clamp(
                    std::chrono::duration<float>(now - last).count(),
                    0.0f, 0.25f);
                last = now;

                if (g_isLoading.load(std::memory_order_acquire)) {
                    return;
                }

                auto* ui = RE::UI::GetSingleton();
                if (!ui || ui->IsMenuOpen(RE::MainMenu::MENU_NAME) || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) {
                    if (Editor::EditorOverlay::Get().IsVisible()) {
                        Editor::EditorOverlay::Get().SetVisibleFromMainThread(false);
                    }
                    return;
                }

                if (g_postLoadReset.exchange(false, std::memory_order_acq_rel)) {
                    g_postLoadGraceSec = 1.5f;
                    g_loggedFirstWorldTick = false;
                }

                // Always keep debug camera snapshot fresh (even while paused in SKSE Menu Framework!).
                const auto cfg = Settings::Get().GetSnapshot();
                Editor::EditorOverlay::Get().ProcessPendingMainThreadActions();
                if (!ui->GameIsPaused() && !ui->IsMenuOpen(RE::FaderMenu::MENU_NAME)) {
                    auto* player = RE::PlayerCharacter::GetSingleton();
                    auto* cell = player ? player->GetParentCell() : nullptr;
                    if (player && player->Is3DLoaded() && cell && cell->IsAttached()) {
                        if (g_postLoadGraceSec > 0.0f) {
                            g_postLoadGraceSec -= dt;
                        } else {
                            if (!g_loggedFirstWorldTick) {
                                g_loggedFirstWorldTick = true;
                                logger::info(
                                    "[Hooks] World loop active in cell '{}' (0x{:08X})",
                                    cell->GetName() ? cell->GetName() : "",
                                    cell->GetFormID());
                                PresetStore::Get().SyncAllAttachedCells(cfg);
                            }
                            DrainPendingCellEvents(cfg);
                            // A runtime settings change that alters what a scan can
                            // find invalidates everything already probed.
                            if (Settings::Get().ConsumeScanDirty()) {
                                MarkerManager::Get().InvalidateAllCellCaches();
                                NavMeshValidator::Get().Clear();
                                SurfaceScanner::Get().Reset();
                                if (cfg.debugLog) {
                                    logger::info("[Hooks] Scan parameters changed, rescanning");
                                }
                            }
                            NavMeshValidator::Get().TickPrewarm();
                            SurfaceScanner::Get().Update(dt, cfg);
                            WaterQuery::Get().Tick(dt);
        PresetStore::Get().AutoSaveTick(dt);
                            Telemetry::Get().Tick(dt, cfg);
                            MarkerManager::Get().Tick(dt, cfg);
                            IdleDirector::Get().Update(dt, cfg);
                        }
                    }
                }
                UI::PublishSnapshot(dt, cfg);
            }
            static inline REL::Relocation<decltype(thunk)> func;
        };

        class CellEventSink final :
            public RE::BSTEventSink<RE::TESCellFullyLoadedEvent>,
            public RE::BSTEventSink<RE::TESCellAttachDetachEvent>
        {
        public:
            static CellEventSink* Get()
            {
                static CellEventSink sink;
                return &sink;
            }

            RE::BSEventNotifyControl ProcessEvent(
                const RE::TESCellFullyLoadedEvent* ev,
                RE::BSTEventSource<RE::TESCellFullyLoadedEvent>*) override
            {
                if (ev && ev->cell && ev->cell->IsAttached()) {
                    std::scoped_lock lk(g_cellEventsMutex);
                    g_pendingInvalidateCells.insert(ev->cell->GetFormID());
                }
                return RE::BSEventNotifyControl::kContinue;
            }

            RE::BSEventNotifyControl ProcessEvent(
                const RE::TESCellAttachDetachEvent* ev,
                RE::BSTEventSource<RE::TESCellAttachDetachEvent>*) override
            {
                if (ev && ev->reference && !ev->attached) {
                    if (auto* cell = ev->reference->GetParentCell(); cell && !cell->IsAttached()) {
                        const auto info = MakeCellDetachInfo(cell);
                        std::scoped_lock lk(g_cellEventsMutex);
                        g_pendingDetachedCells.insert_or_assign(info.cellID, info);
                    }
                }
                return RE::BSEventNotifyControl::kContinue;
            }
        };

    }

    void SetGameLoading(bool loading)
    {
        g_isLoading.store(loading, std::memory_order_release);
        if (loading) {
            ClearPendingCellEvents();
            g_postLoadReset.store(true, std::memory_order_release);
        }
    }

    void NotifyGameLoaded()
    {
        ClearPendingCellEvents();
        g_isLoading.store(false, std::memory_order_release);
        g_postLoadReset.store(true, std::memory_order_release);
    }

    void Install()
    {
        bool expected = false;
        if (!g_hooksInstalled.compare_exchange_strong(expected, true)) {
            return;
        }
        auto& trampoline = SKSE::GetTrampoline();
        REL::Relocation<std::uintptr_t> mainUpdateHook{
            RELOCATION_ID(35565, 36564),
            REL::Relocate(0x748, 0xC26)
        };
        MainUpdateHook::func = trampoline.write_call<5>(mainUpdateHook.address(), MainUpdateHook::thunk);
        logger::info("[Hooks] Installed MainUpdateHook (SE 35565+0x748 / AE 36564+0xC26)");
    }

    void RegisterCellSinks()
    {
        bool expected = false;
        if (!g_sinksRegistered.compare_exchange_strong(expected, true)) {
            return;
        }
        if (auto* holder = RE::ScriptEventSourceHolder::GetSingleton()) {
            holder->AddEventSink<RE::TESCellFullyLoadedEvent>(CellEventSink::Get());
            holder->AddEventSink<RE::TESCellAttachDetachEvent>(CellEventSink::Get());
            logger::info("[Hooks] Registered TESCellFullyLoadedEvent and TESCellAttachDetachEvent sinks");
        }
    }
}
