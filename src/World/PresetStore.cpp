#include "PCH.h"
#include "World/PresetStore.h"

#include "Core/MathUtils.h"
#include "Physics/SurfaceScanner.h"
#include "World/MarkerManager.h"

namespace DynamicSitAndLean
{
    namespace
    {
        constexpr float       kExteriorCellSize = 4096.0f;
        constexpr std::size_t kMaxUndoDepth = 64;

        std::string PathToUtf8(const std::filesystem::path& p)
        {
            try {
                const auto u8 = p.u8string();
                return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
            } catch (...) {
                return "<invalid-path>";
            }
        }

        const RE::TESFile* GetMasterFile(const RE::TESForm* form)
        {
            if (!form || form->IsDynamicForm()) {
                return nullptr;
            }
            const auto formID = form->GetFormID();
            const auto modIndex = static_cast<std::uint8_t>((formID >> 24) & 0xFF);
            if (modIndex == 0xFF) {
                return nullptr;
            }
            auto* dh = RE::TESDataHandler::GetSingleton();
            if (!dh) {
                return nullptr;
            }
            if (modIndex == 0xFE) {
                const auto eslIndex = static_cast<std::uint16_t>((formID >> 12) & 0xFFF);
                return dh->LookupLoadedLightModByIndex(eslIndex);
            }
            return dh->LookupLoadedModByIndex(modIndex);
        }

        bool WriteFileAtomic(const std::filesystem::path& path, std::string_view text)
        {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            auto tmp = path;
            tmp += L".tmp";
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                if (!out) {
                    return false;
                }
                out.write(text.data(), static_cast<std::streamsize>(text.size()));
                out.flush();
                if (!out.good()) {
                    return false;
                }
            }
            std::filesystem::rename(tmp, path, ec);
            if (ec) {
                std::filesystem::remove(tmp, ec);
                return false;
            }
            return true;
        }
    }

    PresetStore& PresetStore::Get()
    {
        static PresetStore instance;
        return instance;
    }

    std::filesystem::path PresetStore::GetPresetsDirectory()
    {
        wchar_t buf[MAX_PATH]{};
        HMODULE self = nullptr;
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&GetPresetsDirectory),
            &self);
        GetModuleFileNameW(self, buf, MAX_PATH);
        return std::filesystem::path(buf).parent_path() / L"DynamicSitAndLean" / L"Presets";
    }

    std::string PresetStore::FormatFormSpec(const RE::TESForm* form)
    {
        if (!form || form->IsDynamicForm()) {
            return {};
        }
        const auto* file = GetMasterFile(form);
        if (!file) {
            return {};
        }
        const auto formID = form->GetFormID();
        if (file->IsLight()) {
            return std::format("0x{:03X}~{}", formID & 0xFFF, file->GetFilename());
        }
        return std::format("0x{:06X}~{}", formID & 0x00FFFFFF, file->GetFilename());
    }

    RE::FormID PresetStore::ResolveFormSpec(std::string_view spec)
    {
        const auto parsed = SplitFormSpec(spec);
        if (!parsed) {
            return 0;
        }
        auto* dh = RE::TESDataHandler::GetSingleton();
        if (!dh) {
            return 0;
        }
        return dh->LookupFormID(parsed->first, parsed->second);
    }

    std::string PresetStore::DescribeCell(
        RE::TESObjectCELL* cell,
        std::string& outCellSpec,
        std::string& outWorldSpec,
        std::int32_t& outCellX,
        std::int32_t& outCellY)
    {
        outCellSpec.clear();
        outWorldSpec.clear();
        outCellX = 0;
        outCellY = 0;
        if (!cell) {
            return {};
        }

        const char* nm = cell->GetName();
        std::string locName = (nm && *nm) ? nm : "";
        if (cell->IsInteriorCell()) {
            outCellSpec = FormatFormSpec(cell);
            if (locName.empty()) {
                const char* edid = cell->GetFormEditorID();
                locName = (edid && *edid) ? edid : std::format("0x{:08X}", cell->GetFormID());
            }
        } else {
            auto* world = cell->GetRuntimeData().worldSpace;
            outWorldSpec = FormatFormSpec(world);
            if (auto* coords = cell->GetCoordinates()) {
                outCellX = coords->cellX;
                outCellY = coords->cellY;
            }
            if (locName.empty() && world) {
                const char* wnm = world->GetName();
                const char* wedid = world->GetFormEditorID();
                locName = (wnm && *wnm) ? wnm : ((wedid && *wedid) ? wedid : std::format("0x{:08X}", world->GetFormID()));
            }
        }
        return locName;
    }

    std::string PresetStore::GenerateEntryId()
    {
        static std::atomic<std::uint32_t> counter{ 0 };
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count();
        return std::format("m{:x}_{:03x}", static_cast<std::uint64_t>(ms), counter.fetch_add(1) & 0xFFF);
    }

    bool PresetStore::CellMatchesEntry(const PresetEntry& e, RE::TESObjectCELL* cell) noexcept
    {
        if (!cell) {
            return false;
        }
        if (e.IsInterior()) {
            return cell->IsInteriorCell() && e.cellID != 0 && cell->GetFormID() == e.cellID;
        }
        if (cell->IsInteriorCell() || e.worldID == 0) {
            return false;
        }
        auto* world = cell->GetRuntimeData().worldSpace;
        auto* coords = world ? cell->GetCoordinates() : nullptr;
        return coords && world->GetFormID() == e.worldID &&
               coords->cellX == e.cellX && coords->cellY == e.cellY;
    }

    void PresetStore::ResolveEntryLocked(PresetEntry& e) const
    {
        e.cellID = e.cellSpec.empty() ? 0 : ResolveFormSpec(e.cellSpec);
        e.worldID = e.worldSpec.empty() ? 0 : ResolveFormSpec(e.worldSpec);
    }

    RE::TESObjectCELL* PresetStore::FindAttachedCellForEntry(const PresetEntry& e) const
    {
        auto* tes = RE::TES::GetSingleton();
        if (!tes) {
            return nullptr;
        }
        RE::TESObjectCELL* found = nullptr;
        tes->ForEachCell([&](RE::TESObjectCELL* c) {
            if (!found && c && c->IsAttached() && CellMatchesEntry(e, c)) {
                found = c;
            }
        });
        return found;
    }

    void PresetStore::PushUndoLocked(UndoOp op)
    {
        if (op.before.empty() && op.after.empty()) {
            return;
        }
        undoStack_.push_back(std::move(op));
        if (undoStack_.size() > kMaxUndoDepth) {
            undoStack_.erase(undoStack_.begin());
        }
        redoStack_.clear();
    }

    void PresetStore::LoadAllFromDisk()
    {
        const auto dir = GetPresetsDirectory();
        std::error_code ec;
        std::vector<PresetEntry> loaded;
        int fileCount = 0;

        if (std::filesystem::exists(dir, ec) && std::filesystem::is_directory(dir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                if (!entry.is_regular_file()) {
                    continue;
                }
                const auto& path = entry.path();
                if (path.extension() != L".json" && path.extension() != L".JSON") {
                    continue;
                }
                std::ifstream in(path, std::ios::binary);
                if (!in) {
                    continue;
                }
                std::ostringstream ss;
                ss << in.rdbuf();
                const std::string stem = PathToUtf8(path.stem());
                std::vector<PresetEntry> fileEntries;
                std::string err;
                if (ParsePresetFileJson(ss.str(), stem, fileEntries, &err)) {
                    ++fileCount;
                    for (auto& pe : fileEntries) {
                        ResolveEntryLocked(pe);
                        loaded.push_back(std::move(pe));
                    }
                } else {
                    logger::warn("[Presets] Failed to parse {}: {}", PathToUtf8(path), err);
                }
            }
        }

        std::scoped_lock lk(mutex_);
        saved_ = loaded;
        working_ = std::move(loaded);
        undoStack_.clear();
        redoStack_.clear();
        generation_.fetch_add(1, std::memory_order_relaxed);
        logger::info("[Presets] Loaded {} preset marker(s) from {} file(s) ({})",
            working_.size(), fileCount, PathToUtf8(dir));
    }

    void PresetStore::OnSave(SKSE::SerializationInterface* intfc)
    {
        if (!intfc) {
            return;
        }
        std::vector<std::pair<std::string, RE::FormID>> rows;
        {
            std::scoped_lock lk(mutex_);
            rows.reserve(coSaveRefs_.size());
            for (const auto& [id, ref] : coSaveRefs_) {
                if (!id.empty() && ref != 0) {
                    rows.emplace_back(id, ref);
                }
            }
        }
        if (!intfc->OpenRecord(kRecordType, kRecordVersion)) {
            logger::error("[Presets] Failed to open co-save record 'PRST'");
            return;
        }
        const auto count = static_cast<std::uint32_t>(rows.size());
        if (!intfc->WriteRecordData(count)) {
            return;
        }
        for (const auto& [id, ref] : rows) {
            const auto len = static_cast<std::uint16_t>(std::min<std::size_t>(id.size(), 0xFFFF));
            if (!intfc->WriteRecordData(len) ||
                !intfc->WriteRecordData(id.data(), len) ||
                !intfc->WriteRecordData(ref)) {
                break;
            }
        }
    }

    void PresetStore::OnLoad(SKSE::SerializationInterface* intfc, std::uint32_t version, std::uint32_t)
    {
        if (version != kRecordVersion) {
            return;
        }
        std::uint32_t count = 0;
        if (!intfc->ReadRecordData(count)) {
            return;
        }
        std::unordered_map<std::string, RE::FormID> map;
        map.reserve(std::min<std::uint32_t>(count, 4096));
        for (std::uint32_t i = 0; i < count && i < 4096; ++i) {
            std::uint16_t len = 0;
            if (!intfc->ReadRecordData(len) || len == 0 || len > 256) {
                break;
            }
            std::string id(len, '\0');
            RE::FormID rawRef = 0;
            if (!intfc->ReadRecordData(id.data(), len) || !intfc->ReadRecordData(rawRef)) {
                break;
            }
            RE::FormID resolved = 0;
            if (intfc->ResolveFormID(rawRef, resolved) && resolved != 0) {
                map.insert_or_assign(std::move(id), resolved);
            }
        }
        std::scoped_lock lk(mutex_);
        coSaveRefs_ = std::move(map);
        logger::info("[Presets] Co-save restored {} preset ref mapping(s)", coSaveRefs_.size());
    }

    void PresetStore::OnRevert()
    {
        std::scoped_lock lk(mutex_);
        coSaveRefs_.clear();
    }

    void PresetStore::OnPostLoadGame(const SettingsData& cfg)
    {
        // Delete orphaned preset refs from the save whose preset entries no longer exist.
        std::vector<RE::FormID> orphans;
        {
            std::scoped_lock lk(mutex_);
            std::unordered_set<std::string> validIds;
            validIds.reserve(working_.size());
            for (const auto& e : working_) {
                validIds.insert(e.id);
            }
            for (auto it = coSaveRefs_.begin(); it != coSaveRefs_.end();) {
                if (!validIds.contains(it->first) || cfg.placementMode == PlacementMode::kAutoOnly) {
                    orphans.push_back(it->second);
                    it = coSaveRefs_.erase(it);
                } else {
                    ++it;
                }
            }
        }

        int cleaned = 0;
        for (const RE::FormID id : orphans) {
            auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
            if (!ref || ref->IsDeleted() || !ref->IsDynamicForm() ||
                !MarkerManager::Get().IsOurBaseForm(ref->GetBaseObject())) {
                continue;
            }
            if (!ref->IsDisabled()) {
                ref->Disable();
            }
            ref->SetDelete(true);
            ++cleaned;
        }
        if (cleaned > 0) {
            logger::info("[Presets] Cleaned {} orphaned preset ref(s) from save", cleaned);
        }

        SyncAllAttachedCells(cfg);
    }

    void PresetStore::SyncCell(RE::TESObjectCELL* cell, const SettingsData& cfg)
    {
        if (!cell || !cell->IsAttached() || cfg.placementMode == PlacementMode::kAutoOnly) {
            return;
        }
        std::vector<std::pair<PresetEntry, RE::FormID>> toSync;
        {
            std::scoped_lock lk(mutex_);
            for (const auto& e : working_) {
                if (CellMatchesEntry(e, cell)) {
                    RE::FormID knownRef = 0;
                    if (const auto it = coSaveRefs_.find(e.id); it != coSaveRefs_.end()) {
                        knownRef = it->second;
                    }
                    toSync.emplace_back(e, knownRef);
                }
            }
        }
        if (toSync.empty()) {
            return;
        }

        for (const auto& [e, knownRef] : toSync) {
            const RE::FormID refID = MarkerManager::Get().SpawnOrAdoptPresetMarker(
                cell,
                e.id,
                e.kind,
                { e.posX, e.posY, e.posZ },
                e.yawDeg * Math::kDegToRad,
                e.floorZ,
                knownRef);
            if (refID != 0) {
                std::scoped_lock lk(mutex_);
                coSaveRefs_[e.id] = refID;
            }
        }

    }

    void PresetStore::SyncAllAttachedCells(const SettingsData& cfg)
    {
        auto* tes = RE::TES::GetSingleton();
        if (!tes) {
            return;
        }
        tes->ForEachCell([&](RE::TESObjectCELL* c) {
            if (c && c->IsAttached()) {
                SyncCell(c, cfg);
            }
        });
    }

    void PresetStore::OnPlacementModeChanged(const SettingsData& cfg)
    {
        if (cfg.placementMode == PlacementMode::kAutoOnly) {
            MarkerManager::Get().ClearPresetMarkers(true);
            {
                std::scoped_lock lk(mutex_);
                coSaveRefs_.clear();
            }
            SurfaceScanner::Get().Reset();
            return;
        }
        if (cfg.placementMode == PlacementMode::kManualOnly) {
            MarkerManager::Get().ClearAutoMarkers(true);
            SurfaceScanner::Get().Reset();
            SyncAllAttachedCells(cfg);
            return;
        }
        // kHybrid
        SyncAllAttachedCells(cfg);
        SurfaceScanner::Get().Reset();
    }

    std::string PresetStore::AddEntry(PresetEntry entry, RE::TESObjectCELL* targetCell, bool recordUndo)
    {
        if (!targetCell || !targetCell->IsAttached()) {
            return {};
        }

        if (entry.cellSpec.empty() && entry.worldSpec.empty()) {
            const std::string locName = DescribeCell(targetCell, entry.cellSpec, entry.worldSpec, entry.cellX, entry.cellY);
            if (entry.locationName.empty()) {
                entry.locationName = locName;
            }
        }
        if (!entry.IsInterior()) {
            entry.cellX = static_cast<std::int32_t>(std::floor(entry.posX / kExteriorCellSize));
            entry.cellY = static_cast<std::int32_t>(std::floor(entry.posY / kExteriorCellSize));
        }
        if (entry.cellSpec.empty() && entry.worldSpec.empty()) {
            return {};
        }
        if (entry.id.empty()) {
            entry.id = GenerateEntryId();
        }
        if (entry.sourceFile.empty()) {
            entry.sourceFile = BuildDefaultPresetFileStem(
                entry.locationName, entry.cellSpec, entry.worldSpec, entry.cellX, entry.cellY);
        }

        {
            std::scoped_lock lk(mutex_);
            ResolveEntryLocked(entry);
            working_.push_back(entry);
            if (recordUndo) {
                UndoOp op{};
                op.after.push_back(entry);
                PushUndoLocked(std::move(op));
            }
            generation_.fetch_add(1, std::memory_order_relaxed);
        }

        const auto cfg = Settings::Get().GetSnapshot();
        if (cfg.placementMode != PlacementMode::kAutoOnly) {
            const RE::FormID refID = MarkerManager::Get().SpawnOrAdoptPresetMarker(
                targetCell,
                entry.id,
                entry.kind,
                { entry.posX, entry.posY, entry.posZ },
                entry.yawDeg * Math::kDegToRad,
                entry.floorZ,
                0);
            if (refID != 0) {
                std::scoped_lock lk(mutex_);
                coSaveRefs_[entry.id] = refID;
            }
        }
        return entry.id;
    }

    bool PresetStore::UpdateEntry(
        const std::string& id,
        MarkerKind kind,
        const RE::NiPoint3& pos,
        float yawDeg,
        float floorZ,
        RE::TESObjectCELL* targetCell,
        bool recordUndo)
    {
        PresetEntry before{};
        PresetEntry after{};
        {
            std::scoped_lock lk(mutex_);
            auto it = std::ranges::find(working_, id, &PresetEntry::id);
            if (it == working_.end()) {
                return false;
            }
            before = *it;
            it->kind = kind;
            it->posX = pos.x;
            it->posY = pos.y;
            it->posZ = pos.z;
            it->yawDeg = std::fmod(yawDeg + 3600.0f, 360.0f);
            it->floorZ = floorZ;
            if (!it->IsInterior()) {
                it->cellX = static_cast<std::int32_t>(std::floor(pos.x / kExteriorCellSize));
                it->cellY = static_cast<std::int32_t>(std::floor(pos.y / kExteriorCellSize));
            }
            after = *it;
            if (recordUndo && !before.SamePose(after)) {
                UndoOp op{};
                op.before.push_back(before);
                op.after.push_back(after);
                PushUndoLocked(std::move(op));
            }
            generation_.fetch_add(1, std::memory_order_relaxed);
        }

        const auto cfg = Settings::Get().GetSnapshot();
        if (cfg.placementMode != PlacementMode::kAutoOnly) {
            const RE::FormID refID = MarkerManager::Get().UpdatePresetMarkerPose(
                after.id,
                targetCell,
                after.kind,
                { after.posX, after.posY, after.posZ },
                after.yawDeg * Math::kDegToRad,
                after.floorZ);
            if (refID != 0) {
                std::scoped_lock lk(mutex_);
                coSaveRefs_[after.id] = refID;
            }
        }
        return true;
    }

    void PresetStore::RecordPoseUndoStep(const std::string& id, const PresetEntry& before, const PresetEntry& after)
    {
        if (id.empty() || before.SamePose(after)) {
            return;
        }
        std::scoped_lock lk(mutex_);
        UndoOp op{};
        op.before.push_back(before);
        op.after.push_back(after);
        PushUndoLocked(std::move(op));
    }

    bool PresetStore::RemoveEntry(const std::string& id, bool recordUndo)
    {
        PresetEntry removed{};
        {
            std::scoped_lock lk(mutex_);
            auto it = std::ranges::find(working_, id, &PresetEntry::id);
            if (it == working_.end()) {
                return false;
            }
            removed = *it;
            working_.erase(it);
            coSaveRefs_.erase(id);
            if (recordUndo) {
                UndoOp op{};
                op.before.push_back(removed);
                PushUndoLocked(std::move(op));
            }
            generation_.fetch_add(1, std::memory_order_relaxed);
        }
        MarkerManager::Get().RemovePresetMarker(id, true);
        return true;
    }

    std::string PresetStore::AdoptAutoMarker(RE::TESObjectCELL* cell, RE::FormID autoRefID)
    {
        if (!cell || !cell->IsAttached() || autoRefID == 0) {
            return {};
        }

        // Find the marker among this cell's auto markers, so a stale FormID from the
        // editor snapshot cannot adopt something that is no longer there.
        const auto autos = MarkerManager::Get().GetAutoMarkersInCell(cell->GetFormID());
        const auto mit = std::ranges::find_if(
            autos, [&](const ActiveMarker& m) { return m.refID == autoRefID; });
        if (mit == autos.end()) {
            return {};
        }

        std::string cellSpec, worldSpec;
        std::int32_t cx = 0, cy = 0;
        const std::string locName = DescribeCell(cell, cellSpec, worldSpec, cx, cy);
        if (cellSpec.empty() && worldSpec.empty()) {
            return {};
        }

        PresetEntry e{};
        e.id = GenerateEntryId();
        e.kind = mit->kind;
        e.cellSpec = cellSpec;
        e.worldSpec = worldSpec;
        e.cellX = worldSpec.empty() ? 0 : static_cast<std::int32_t>(std::floor(mit->pos.x / kExteriorCellSize));
        e.cellY = worldSpec.empty() ? 0 : static_cast<std::int32_t>(std::floor(mit->pos.y / kExteriorCellSize));
        e.posX = mit->pos.x;
        e.posY = mit->pos.y;
        e.posZ = mit->pos.z;
        e.yawDeg = std::fmod(mit->yaw * Math::kRadToDeg + 3600.0f, 360.0f);
        e.floorZ = mit->floorZ;
        e.locationName = locName;
        e.sourceFile = BuildDefaultPresetFileStem(locName, cellSpec, worldSpec, e.cellX, e.cellY);
        e.adopted = true;  // keeps the cell auto-scanning

        // Hand the live reference over instead of despawning and respawning it: the
        // marker keeps its identity, so anyone already sitting on it stays seated.
        if (!MarkerManager::Get().DetachAutoMarker(autoRefID)) {
            return {};
        }

        UndoOp op{};
        {
            std::scoped_lock lk(mutex_);
            ResolveEntryLocked(e);
            working_.push_back(e);
            op.after.push_back(e);
            PushUndoLocked(std::move(op));
            generation_.fetch_add(1, std::memory_order_relaxed);
        }

        const auto cfg = Settings::Get().GetSnapshot();
        if (cfg.placementMode != PlacementMode::kAutoOnly) {
            const RE::FormID refID = MarkerManager::Get().SpawnOrAdoptPresetMarker(
                cell, e.id, e.kind, { e.posX, e.posY, e.posZ },
                e.yawDeg * Math::kDegToRad, e.floorZ, autoRefID);
            if (refID != 0) {
                std::scoped_lock lk(mutex_);
                coSaveRefs_[e.id] = refID;
            }
        }
        return e.id;
    }

    std::size_t PresetStore::CaptureAutoMarkersInCell(RE::TESObjectCELL* cell)
    {
        if (!cell || !cell->IsAttached()) {
            return 0;
        }
        const auto autos = MarkerManager::Get().GetAutoMarkersInCell(cell->GetFormID());
        if (autos.empty()) {
            return 0;
        }

        std::string cellSpec, worldSpec;
        std::int32_t cx = 0, cy = 0;
        const std::string locName = DescribeCell(cell, cellSpec, worldSpec, cx, cy);
        if (cellSpec.empty() && worldSpec.empty()) {
            return 0;
        }

        UndoOp op{};
        std::vector<PresetEntry> added;
        added.reserve(autos.size());

        for (const auto& m : autos) {
            PresetEntry e{};
            e.id = GenerateEntryId();
            e.kind = m.kind;
            e.cellSpec = cellSpec;
            e.worldSpec = worldSpec;
            e.cellX = worldSpec.empty() ? 0 : static_cast<std::int32_t>(std::floor(m.pos.x / kExteriorCellSize));
            e.cellY = worldSpec.empty() ? 0 : static_cast<std::int32_t>(std::floor(m.pos.y / kExteriorCellSize));
            e.posX = m.pos.x;
            e.posY = m.pos.y;
            e.posZ = m.pos.z;
            e.yawDeg = std::fmod(m.yaw * Math::kRadToDeg + 3600.0f, 360.0f);
            e.floorZ = m.floorZ;
            e.locationName = locName;
            e.sourceFile = BuildDefaultPresetFileStem(locName, cellSpec, worldSpec, e.cellX, e.cellY);
            {
                std::scoped_lock lk(mutex_);
                ResolveEntryLocked(e);
            }
            added.push_back(e);
        }

        MarkerManager::Get().ClearAutoMarkersInCell(cell->GetFormID(), true);

        const auto cfg = Settings::Get().GetSnapshot();
        {
            std::scoped_lock lk(mutex_);
            for (const auto& e : added) {
                working_.push_back(e);
                op.after.push_back(e);
            }
            PushUndoLocked(std::move(op));
            generation_.fetch_add(1, std::memory_order_relaxed);
        }

        if (cfg.placementMode != PlacementMode::kAutoOnly) {
            for (const auto& e : added) {
                const RE::FormID refID = MarkerManager::Get().SpawnOrAdoptPresetMarker(
                    cell, e.id, e.kind, { e.posX, e.posY, e.posZ }, e.yawDeg * Math::kDegToRad, e.floorZ, 0);
                if (refID != 0) {
                    std::scoped_lock lk(mutex_);
                    coSaveRefs_[e.id] = refID;
                }
            }
        }
        return added.size();
    }

    std::size_t PresetStore::ClearEntriesInCell(RE::TESObjectCELL* cell)
    {
        if (!cell) {
            return 0;
        }
        UndoOp op{};
        {
            std::scoped_lock lk(mutex_);
            std::erase_if(working_, [&](const PresetEntry& e) {
                if (!CellMatchesEntry(e, cell)) {
                    return false;
                }
                op.before.push_back(e);
                coSaveRefs_.erase(e.id);
                return true;
            });
            if (op.before.empty()) {
                return 0;
            }
            PushUndoLocked(std::move(op));
            generation_.fetch_add(1, std::memory_order_relaxed);
        }
        for (const auto& e : op.before) {
            MarkerManager::Get().RemovePresetMarker(e.id, true);
        }
        return op.before.size();
    }

    void PresetStore::ApplySnapshotDiff(const std::vector<PresetEntry>& fromList, const std::vector<PresetEntry>& toList)
    {
        const auto cfg = Settings::Get().GetSnapshot();
        // Remove entries in fromList that aren't in toList
        for (const auto& oldE : fromList) {
            if (std::ranges::find(toList, oldE.id, &PresetEntry::id) == toList.end()) {
                {
                    std::scoped_lock lk(mutex_);
                    std::erase_if(working_, [&](const PresetEntry& x) { return x.id == oldE.id; });
                    coSaveRefs_.erase(oldE.id);
                }
                MarkerManager::Get().RemovePresetMarker(oldE.id, true);
            }
        }
        // Add or update entries from toList
        for (const auto& newE : toList) {
            PresetEntry copy = newE;
            {
                std::scoped_lock lk(mutex_);
                ResolveEntryLocked(copy);
                auto it = std::ranges::find(working_, copy.id, &PresetEntry::id);
                if (it == working_.end()) {
                    working_.push_back(copy);
                } else {
                    *it = copy;
                }
            }
            if (cfg.placementMode != PlacementMode::kAutoOnly) {
                if (auto* cell = FindAttachedCellForEntry(copy)) {
                    const RE::FormID refID = MarkerManager::Get().UpdatePresetMarkerPose(
                        copy.id, cell, copy.kind, { copy.posX, copy.posY, copy.posZ },
                        copy.yawDeg * Math::kDegToRad, copy.floorZ);
                    if (refID != 0) {
                        std::scoped_lock lk(mutex_);
                        coSaveRefs_[copy.id] = refID;
                    }
                }
            }
        }
        generation_.fetch_add(1, std::memory_order_relaxed);
    }

    bool PresetStore::Undo()
    {
        UndoOp op{};
        {
            std::scoped_lock lk(mutex_);
            if (undoStack_.empty()) {
                return false;
            }
            op = std::move(undoStack_.back());
            undoStack_.pop_back();
            redoStack_.push_back(op);
        }
        ApplySnapshotDiff(op.after, op.before);
        return true;
    }

    bool PresetStore::Redo()
    {
        UndoOp op{};
        {
            std::scoped_lock lk(mutex_);
            if (redoStack_.empty()) {
                return false;
            }
            op = std::move(redoStack_.back());
            redoStack_.pop_back();
            undoStack_.push_back(op);
        }
        ApplySnapshotDiff(op.before, op.after);
        return true;
    }

    void PresetStore::AutoSaveTick(float dtSec)
    {
        if (!HasUnsavedChanges()) {
            autoSaveTimer_ = 0.0f;
            autoSaveSeenGen_ = generation_.load(std::memory_order_relaxed);
            return;
        }
        const std::uint64_t gen = generation_.load(std::memory_order_relaxed);
        if (gen != autoSaveSeenGen_) {
            // Still being edited: restart the delay instead of writing mid-drag.
            autoSaveSeenGen_ = gen;
            autoSaveTimer_ = 1.5f;
            return;
        }
        autoSaveTimer_ -= dtSec;
        if (autoSaveTimer_ > 0.0f) {
            return;
        }
        autoSaveTimer_ = 0.0f;
        SaveAll(nullptr);
        autoSaveSeenGen_ = generation_.load(std::memory_order_relaxed);
    }

    bool PresetStore::SaveAll(std::string* outMessage)
    {
        std::map<std::string, std::vector<PresetEntry>> byFile;
        std::unordered_map<std::string, std::string>    normalizedStems;
        std::set<std::string>                           oldFiles;
        {
            std::scoped_lock lk(mutex_);
            for (const auto& e : saved_) {
                if (!e.sourceFile.empty()) {
                    oldFiles.insert(SanitizePresetFileStem(e.sourceFile));
                }
            }
            for (const auto& e : working_) {
                const std::string stem = e.sourceFile.empty()
                    ? BuildDefaultPresetFileStem(e.locationName, e.cellSpec, e.worldSpec, e.cellX, e.cellY)
                    : SanitizePresetFileStem(e.sourceFile);
                PresetEntry copy = e;
                copy.sourceFile = stem;
                normalizedStems.emplace(e.id, stem);
                byFile[stem].push_back(std::move(copy));
            }
        }

        const auto dir = GetPresetsDirectory();
        int written = 0;
        int removed = 0;
        bool ok = true;

        for (const auto& [stem, list] : byFile) {
            const std::string locName = list.front().locationName;
            const std::string json = SerializePresetFileJson(locName, list);
            const auto path = dir / (stem + ".json");
            if (WriteFileAtomic(path, json)) {
                ++written;
            } else {
                ok = false;
                logger::error("[Presets] Failed to write {}", PathToUtf8(path));
            }
        }

        if (ok) {
            std::error_code ec;
            for (const auto& oldStem : oldFiles) {
                if (!byFile.contains(oldStem)) {
                    const auto path = dir / (oldStem + ".json");
                    if (std::filesystem::exists(path, ec) && std::filesystem::remove(path, ec)) {
                        ++removed;
                    }
                }
            }

            std::scoped_lock lk(mutex_);
            for (auto& e : working_) {
                if (const auto it = normalizedStems.find(e.id); it != normalizedStems.end()) {
                    e.sourceFile = it->second;
                }
            }
            saved_ = working_;
            generation_.fetch_add(1, std::memory_order_relaxed);
            if (outMessage) {
                *outMessage = std::format("Saved {} preset file(s) ({} removed)", written, removed);
            }
            logger::info("[Presets] Saved {} file(s), removed {} empty file(s) in {}", written, removed, PathToUtf8(dir));
        } else if (outMessage) {
            *outMessage = "Failed to save one or more preset files";
        }
        return ok;
    }

    bool PresetStore::CanUndo() const
    {
        std::scoped_lock lk(mutex_);
        return !undoStack_.empty();
    }

    bool PresetStore::CanRedo() const
    {
        std::scoped_lock lk(mutex_);
        return !redoStack_.empty();
    }

    bool PresetStore::HasUnsavedChanges() const
    {
        std::scoped_lock lk(mutex_);
        if (saved_.size() != working_.size()) {
            return true;
        }
        for (const auto& w : working_) {
            const auto it = std::ranges::find(saved_, w.id, &PresetEntry::id);
            if (it == saved_.end() || !it->SamePose(w)) {
                return true;
            }
        }
        return false;
    }

    std::optional<PresetEntry> PresetStore::GetEntry(const std::string& id) const
    {
        std::scoped_lock lk(mutex_);
        const auto it = std::ranges::find(working_, id, &PresetEntry::id);
        return (it != working_.end()) ? std::optional<PresetEntry>{ *it } : std::nullopt;
    }

    std::vector<PresetEntry> PresetStore::GetEntriesForLocation(std::string_view locKey) const
    {
        std::vector<PresetEntry> out;
        std::scoped_lock lk(mutex_);
        for (const auto& e : working_) {
            if (e.LocationKey() == locKey) {
                out.push_back(e);
            }
        }
        return out;
    }

    std::size_t PresetStore::GetTotalCount() const
    {
        std::scoped_lock lk(mutex_);
        return working_.size();
    }
}
