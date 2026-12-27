#include "PCH.h"

#include "AI/IdleDirector.h"
#include "Core/Settings.h"
#include "Editor/EditorInput.h"
#include "Editor/EditorMode.h"
#include "Editor/EditorOverlay.h"
#include "Hooks.h"
#include "Physics/SurfaceScanner.h"
#include "UI/MenuAndDebugUI.h"
#include "Version.h"
#include "World/MarkerManager.h"
#include "World/NavMeshValidator.h"
#include "World/PresetStore.h"

namespace
{
    void InitializeLog()
    {
        auto dir = logger::log_directory();
        if (!dir) {
            return;
        }
        const auto path = *dir / "DynamicSitAndLean.log";
        const auto prevPath = *dir / "DynamicSitAndLean.prev.log";
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) {
            std::filesystem::rename(path, prevPath, ec);
            if (ec) {
                ec.clear();
                std::filesystem::copy_file(path, prevPath, std::filesystem::copy_options::overwrite_existing, ec);
            }
        }
        auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path.string(), true);
        auto log = std::make_shared<spdlog::logger>("global log", std::move(sink));
        log->set_level(spdlog::level::info);
        log->flush_on(spdlog::level::info);
        spdlog::set_default_logger(std::move(log));
        spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");
    }

    void OnSave(SKSE::SerializationInterface* intfc)
    {
        DynamicSitAndLean::MarkerManager::Get().OnSave(intfc);
        DynamicSitAndLean::PresetStore::Get().OnSave(intfc);
    }

    void OnLoad(SKSE::SerializationInterface* intfc)
    {
        std::uint32_t type = 0;
        std::uint32_t version = 0;
        std::uint32_t length = 0;
        while (intfc->GetNextRecordInfo(type, version, length)) {
            if (type == DynamicSitAndLean::MarkerManager::kRecordType) {
                DynamicSitAndLean::MarkerManager::Get().OnLoad(intfc, version, length);
            } else if (type == DynamicSitAndLean::PresetStore::kRecordType) {
                DynamicSitAndLean::PresetStore::Get().OnLoad(intfc, version, length);
            }
        }
    }

    void OnRevert(SKSE::SerializationInterface*)
    {
        DynamicSitAndLean::Editor::EditorOverlay::Get().ResetOnGameLoad();
        DynamicSitAndLean::Editor::EditorMode::Get().Reset();
        DynamicSitAndLean::Hooks::NotifyGameLoaded();
        DynamicSitAndLean::IdleDirector::Get().Reset();
        DynamicSitAndLean::SurfaceScanner::Get().Reset();
        DynamicSitAndLean::MarkerManager::Get().OnRevert();
        DynamicSitAndLean::PresetStore::Get().OnRevert();
        DynamicSitAndLean::NavMeshValidator::Get().Clear();
        DynamicSitAndLean::UI::ClearSnapshot();
    }

    void OnSKSEMessage(SKSE::MessagingInterface::Message* msg)
    {
        if (!msg) {
            return;
        }
        switch (msg->type) {
        case SKSE::MessagingInterface::kPostLoad:
            DynamicSitAndLean::UI::RegisterMenuFramework();
            break;
        case SKSE::MessagingInterface::kPostPostLoad:
            DynamicSitAndLean::Editor::EditorInput::Get().Install();
            break;
        case SKSE::MessagingInterface::kDataLoaded:
            DynamicSitAndLean::MarkerManager::Get().ResolveBaseForms();
            DynamicSitAndLean::IdleDirector::Get().ResolveForms();
            DynamicSitAndLean::PresetStore::Get().LoadAllFromDisk();
            DynamicSitAndLean::Hooks::Install();
            DynamicSitAndLean::Hooks::RegisterCellSinks();
            DynamicSitAndLean::Editor::EditorOverlay::Get().Activate();
            break;
        case SKSE::MessagingInterface::kPreLoadGame:
            logger::info("[Main] Lifecycle event kPreLoadGame — pausing world loop");
            DynamicSitAndLean::Editor::EditorOverlay::Get().ResetOnGameLoad();
            DynamicSitAndLean::Hooks::SetGameLoading(true);
            DynamicSitAndLean::UI::ClearSnapshot();
            break;
        case SKSE::MessagingInterface::kPostLoadGame:
        case SKSE::MessagingInterface::kNewGame:
            logger::info(
                "[Main] Lifecycle event {} — resetting runtime state",
                msg->type == SKSE::MessagingInterface::kNewGame ? "kNewGame" : "kPostLoadGame");
            DynamicSitAndLean::Editor::EditorOverlay::Get().ResetOnGameLoad();
            DynamicSitAndLean::Editor::EditorMode::Get().Reset();
            DynamicSitAndLean::Hooks::NotifyGameLoaded();
            DynamicSitAndLean::IdleDirector::Get().Reset();
            DynamicSitAndLean::SurfaceScanner::Get().Reset();
            DynamicSitAndLean::MarkerManager::Get().OnPostLoadGame();
            DynamicSitAndLean::PresetStore::Get().OnPostLoadGame(DynamicSitAndLean::Settings::Get().GetSnapshot());
            DynamicSitAndLean::NavMeshValidator::Get().Clear();
            break;
        default:
            break;
        }
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* skse)
{
    SKSE::InitInfo initInfo{};
    initInfo.log = false;
    SKSE::Init(skse, initInfo);

    InitializeLog();
    logger::info(
        "{} v{} loading (runtime {})",
        Version::DISPLAY_NAME,
        Version::STRING,
        skse->RuntimeVersion().string());

    SKSE::AllocTrampoline(128);
    DynamicSitAndLean::Settings::Get().Load();
    // Install innermost Renderer::End hook early (before other plugins' kDataLoaded).
    DynamicSitAndLean::Editor::EditorOverlay::Get().Install();

    if (const auto* messaging = SKSE::GetMessagingInterface()) {
        messaging->RegisterListener(OnSKSEMessage);
    }
    if (auto* ser = SKSE::GetSerializationInterface()) {
        ser->SetUniqueID(DynamicSitAndLean::MarkerManager::kSerializationID);
        ser->SetSaveCallback(OnSave);
        ser->SetLoadCallback(OnLoad);
        ser->SetRevertCallback(OnRevert);
    }

    return true;
}
