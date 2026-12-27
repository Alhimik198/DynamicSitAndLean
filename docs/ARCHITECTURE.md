# Архитектура Dynamic Sit & Lean

`DynamicSitAndLean` — нативный SKSE-плагин (`C++23`, `CommonLibSSE-NG`, мульти-рантайм `SE 1.5.97` + `AE 1.6.x`) без `.esp`/`.esl` и Papyrus-скриптов.

## Модули

| Модуль | Файлы | Задача |
|---|---|---|
| **Entry** | [src/main.cpp](file:///D:/SKSE_dev/DynamicSitAndLean/src/main.cpp) | `SKSE::Init(..., {.log = false})`, spdlog-логер с ротацией `DynamicSitAndLean.prev.log`, трамплин `128` байт, ранняя установка `EditorOverlay` (innermost hook), `EditorInput` на `kPostPostLoad`, регистрация `'MRKS'` + `'PRST'`. |
| **Core Math & Settings** | [MathUtils.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/Core/MathUtils.h), [Settings.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/Core/Settings.h), [Settings.cpp](file:///D:/SKSE_dev/DynamicSitAndLean/src/Core/Settings.cpp) | Векторная математика (`SitMarkerZ` / `SitSeatZFromMarkerZ`, `GridIndex` / `GridRingFor`), `MarkerKind`, `PlacementMode`, `ParseDirectInputKeySpec`/`ResolveEditorHotkeyCode`, перевод `dir <-> Skyrim yaw`, `IsBlacklistedName`, `ClassifyPackageTemplate`, чтение/запись и клампинг INI включая `[Editor]`, атомарная версия настроек `Settings::GetVersion()` и флаг пересканирования `scanDirty_` (`DSL_UNIT_TEST`). |
| **PresetData & PresetStore** | [PresetData.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/World/PresetData.h), [PresetData.cpp](file:///D:/SKSE_dev/DynamicSitAndLean/src/World/PresetData.cpp), [PresetStore.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/World/PresetStore.h), [PresetStore.cpp](file:///D:/SKSE_dev/DynamicSitAndLean/src/World/PresetStore.cpp) | JSON-пресеты локаций (`Data\SKSE\Plugins\DynamicSitAndLean\Presets\*.json`), `FormSpec`, атомарная запись с нормализацией `sourceFile` и безопасной очисткой устаревших файлов только при успешной записи, Undo/Redo, очистка авто-маркеров при `skipAutoInPresetCells`, конвертация авто-маркеров в пресет (`CaptureAutoMarkersInCell`) и косейв-синхронизация `'PRST'`. |
| **SurfaceScanner** | [SurfaceScanner.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/Physics/SurfaceScanner.h), [SurfaceScanner.cpp](file:///D:/SKSE_dev/DynamicSitAndLean/src/Physics/SurfaceScanner.cpp) | Покадровый (с бюджетом `rayBudgetPerFrame`) Havok-сканер с гейтами `PlacementMode`/`skipAutoInPresetCells`, `CastSolidRay()` для редактора, троттлингом сводки `settled` (смена ячейки/счётчиков или раз в `15 с`) и zero-allocation счётчиком `RejectReason`. |
| **NavMeshValidator** | [NavMeshValidator.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/World/NavMeshValidator.h), [NavMeshValidator.cpp](file:///D:/SKSE_dev/DynamicSitAndLean/src/World/NavMeshValidator.cpp) | 2D-пространственный индекс `NavMeshSpatialGrid` (`256` ед., `DSL_UNIT_TEST`) поверх `RE::BSNavmesh` загруженных ячеек + предпрогрев по одной ячейке за кадр + `GatherOverlappingAttachedCells()`. |
| **MarkerManager** | [MarkerManager.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/World/MarkerManager.h), [MarkerManager.cpp](file:///D:/SKSE_dev/DynamicSitAndLean/src/World/MarkerManager.cpp) | Раздельные счётчики `kAuto`/`kPreset`, защита пресетов от вытеснения, 320-ед. пространственный индекс проверки расстояний, `FindFreeMarkersInReach(spaceID, ...)`, `IsMarkerRefReady()`, `MoveMarkerRef()` (`RELOCATION_ID(56227, 56626)`), фильтрация сиротских динамических наших `FURN` в `EnsureCellCache`, `ResolveFormID` и косейв `'MRKS'` только для авто-маркеров. |
| **IdleDirector** | [IdleDirector.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/AI/IdleDirector.h), [IdleDirector.cpp](file:///D:/SKSE_dev/DynamicSitAndLean/src/AI/IdleDirector.cpp) | Двухэтапный планировщик простаивающих NPC с предрезолвленным `ActorTypeNPC`, `ClassifyPackageTemplate()`, `IsMarkerRefReady()`, перебором до 4 ближайших кандидатов по `IsLineClear()`, `kTravel -> ActivateRef` и периодической сводкой раз в `12 с` при `bDebugLog = 1`. |
| **Editor (Variant B)** | [EditorInput.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/Editor/EditorInput.h), [EditorMode.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/Editor/EditorMode.h), [EditorGizmo.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/Editor/EditorGizmo.h), [EditorOverlay.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/Editor/EditorOverlay.h) | Полноценный 3D-редактор в стиле `Krypton`: `ProcessInputQueue + 0x7B` (F8, ПКМ Free Look с автосбросом на `WM_KILLFOCUS`, колесо), луч из курсора и авто-выравнивание поверхностей + NavMesh в целевой ячейке, lock-free `EditorGizmo::ResetDrag()`, коалесинг слайдеров панели в 1 шаг Undo, скрытие оверлея в меню и изоляция ImGui на `Renderer::End + 0x9`. |
| **Hooks** | [Hooks.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/Hooks.h), [Hooks.cpp](file:///D:/SKSE_dev/DynamicSitAndLean/src/Hooks.cpp) | `MainUpdateHook` (`RELOCATION_ID(35565, 36564)`), `DrainPendingCellEvents()` с `PresetStore::SyncCell()`, `ProcessPendingMainThreadActions()` для закрытия редактора на главном потоке. |
| **MenuAndDebugUI** | [MenuAndDebugUI.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/UI/MenuAndDebugUI.h), [MenuAndDebugUI.cpp](file:///D:/SKSE_dev/DynamicSitAndLean/src/UI/MenuAndDebugUI.cpp) | Единственная TU с `SKSEMenuFramework.h`: вкладки `Settings` (EN/RU, включая `Editor` и переключатель режима), `Debug & Visualizer` (счётчики `Preset`/`Auto`, тег `[P]`), кнопка открытия 3D-редактора и автоскрытие при активном `EditorOverlay`. |

## Проверенная геометрия ванильных маркеров (`Skyrim.esm` / `Skyrim - Meshes0.bsa`)

| Тип | FormID / EditorID | `BSFurnitureMarkerNode` | Точки входа | Коллизия | Расчёт позиции |
|---|---|---|---|---|---|
| `kSit` | `0x00037A1E` (`InvisibleChairMarkerF`) | `offset = (0, 0, +34)`, `heading = 0°` | `0x0D` (`Front\|Left\|Right`) | отсутствует | `pos = (seatX, seatY, topZ - 34 + fSeatZOffset)`, `yaw = atan2(outN.x, outN.y)` |
| `kWallLean` | `0x00052FF5` (`WallLeanMarker`) | `offset = (0, 0, 0)`, `heading = 0°` | `0x01` (`Front`) | отсутствует | `pos = wallPt + outN * fWallStandOffset` на `floorZ`, `yaw = atan2(outN.x, outN.y)` |
| `kRailLean` | `0x00070EA1` (`RailLeanMarker`) | `offset = (0, 0, 0)`, `heading = 180°` | `0x02` (`Behind`) | отсутствует | `pos = railPt + outN * fRailStandOffset` на `floorZ`, `yaw = atan2(outN.x, outN.y)` |

## Потокобезопасность

- Все запросы к Havok, `TESDataHandler`, `TESObjectREFR` и `ProcessLists` выполняются строго на главном потоке внутри `MainUpdateHook` или `SKSE::GetTaskInterface()->AddTask`.
- `CellEventSink` (`TESCellFullyLoadedEvent` / `TESCellAttachDetachEvent`) только кладёт `FormID` в `std::unordered_set` под `std::mutex`; фактическая очистка и удаление маркеров происходят в `DrainPendingCellEvents()` на главном потоке.
- Цикл мира приостанавливается на `kPreLoadGame` (возобновляется в `kPostLoadGame`/`kNewGame`; `OnRevert` не блокирует цикл для совместимости с консольным `coc`), а после загрузки действует grace-пауза `1.5 с` с проверкой `player->Is3DLoaded() && cell->IsAttached()`.
- В `IdleDirector` не используется `RE::Actor::IsInBleedout()` (в `CommonLibSSE-NG-alandtse` объявлен с нулевым AE ID `RELOCATION_ID(48461, 0)`) — состояние проверяется через `boolFlags` и `ActorState`.
- `MenuAndDebugUI` читает потокобезопасную копию `FrameSnapshot` (под `std::mutex`), очищаемую через `UI::ClearSnapshot()` при загрузке/откате, синхронизирует `edit` по `Settings::GetVersion()`, а кнопки действий ставят задачи в `AddTask`.
- `EditorGizmo` владеет состоянием перетаскивания строго на рендер-потоке; главный поток запрашивает сброс только через lock-free `resetRequested_`.
- `SKSEMenuFramework` переинициализируется в `kPostLoad`, чтобы не зависеть от алфавитного порядка загрузки DLL.
- В проекте **не вызывается** `new RE::ExtraDataList()` (исключён баг недоаллокации мульти-рантайм `CommonLibSSE-NG`).

## Сериализация (Zero-Save-Bloat)

- Unique ID: `'DSAL'`.
- Запись `'MRKS'` v1: количество + массив `FormID` динамических **авто-маркеров** (`MarkerSource::kAuto`). В `OnPostLoadGame` занятые актёром маркеры переподхватываются, остальные удаляются (`Disable()` + `SetDelete(true)`).
- Запись `'PRST'` v1: таблица `presetId -> FormID` для ручных/пресетных маркеров (`MarkerSource::kPreset`). Сами координаты и типы хранятся в JSON-файлах `Data\SKSE\Plugins\DynamicSitAndLean\Presets\*.json`; удалённые из JSON референсы чистятся при загрузке, существующие переиспользуются и синхронизируются с позой пресета.
