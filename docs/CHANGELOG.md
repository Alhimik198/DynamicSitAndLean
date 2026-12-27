# Changelog — Dynamic Sit & Lean

## [1.3.0] — 2026-12-27
### Добавлено
- **C-экспорты для внешнего тестового стенда** (`src/Telemetry.cpp`): `DSL_GetMarkersJson`, `DSL_Rescan`, `DSL_UseMarker`, `DSL_SetOption`. Зовутся из чужого потока, поэтому ни один не трогает объекты игры: JSON строится на игровом потоке в `Telemetry::Tick` и лежит под мьютексом, остальные три кладут команду в очередь. Правила расстановки не затронуты.
- **Журнал отказов на 200 записей** (`SurfaceScanner::GetRejectLogSnapshot`), независимый от `bDebugDraw` — старый `rejected_` остался привязан к отрисовке.
- **Объект, на который попал луч**, запоминается у маркера (`hitRefID`, `hitBaseID`, `hitFormType`, `hitName`) и отдаётся в JSON. Только телеметрия: ни одно решение о размещении эти поля не читает. Нужно, чтобы отличить стол от лавки.
- **`IdleDirector::ForceUseMarker`** — посадить названного НПС на названный маркер в обход проверки пригодности, шанса и линии видимости; два пути (`ActivateRef` вблизи, иначе резерв + travel-пакет) те же, что у директора.

### Известные пробелы
- `clearance` в JSON всегда `null`: просветы вперёд и в стороны сейчас нигде не сохраняются, а измерить их значит добавить лучи и изменить стоимость скана. Поле оставлено явным, а не выдумано.
- Состояния «кандидат» нет: точка либо становится маркером, либо попадает в `recentRejects`. `state` бывает `active`, `reserved`, `occupied`.
- У маркеров из сейва и поставленных вручную блок `hit` пустой: для них ничего не трассировалось.

## [1.2.1] — 2026-12-22
### Исправлено
- **Кнопка «Пригласить» почти всегда отвечала «no free marker in reach».** Две причины. Первая: ручное приглашение искало маркеры в радиусе `fDirectorReach` (400 единиц, примерно 6 метров) вокруг НПС — этот радиус задуман для НПС, которые садятся сами, а не для прямого приказа. Теперь при ручном приглашении радиус не менее 1500 единиц, а допустимая разница высоты — 120 вместо 54; автоматический режим не изменился. Вторая: `InviteNearestIdleNPC` брал ровно одного — ближайшего к игроку — НПС и сдавался, если именно ему маркер был не по руке. Теперь перебираются все подходящие НПС по возрастанию дистанции, пока кто-то не пойдёт.
- **Сообщение об отказе стало содержательным:** при ручном приглашении оно называет расстояние до ближайшего свободного маркера, разницу высот и оба лимита, а также число опробованных НПС; отдельно различается случай «свободных маркеров нет вообще». Текст счётчиков автоматического режима не тронут, чтобы не ломать сравнение в диагностике.

## [1.2.0] — 2026-12-22
### Исправлено
- **Сканирование в гибридном режиме переставало работать после первого же ручного маркера.** Причина — `bSkipAutoInPresetCells` (по умолчанию было `1`): как только в ячейке появлялся хоть один ручной маркер, все авто-маркеры ячейки удалялись (`ClearAutoMarkersInCell`), а `SurfaceScanner::Update` для этой ячейки выходил сразу. Настройка и всё её поведение удалены: автоматические и ручные маркеры теперь всегда сосуществуют в одной ячейке. Наложения не будет: проверка `IsSpotAllowed` и так считает дистанцию до маркеров любого происхождения. Ключ `bSkipAutoInPresetCells` в INI читается и игнорируется, старые файлы не ломаются.

### Изменено
- **Маркеры рисуются человеческими силуэтами** вместо проволочных рамок: сидящая фигура, фигура у стены и фигура, опёршаяся на перила (`include/Editor/BodyPose.h`, `DrawBody3D`). Поза строится в плоскости разворота маркера, так что сама форма показывает, что именно там будет делать НПС. Круг на полу и стрелка направления сохранены.
- **Попадание курсором считается по всему телу**, а не по одной спроецированной точке: расстояние до отрезка «голова–ноги» в экранных координатах с запасом 26 пикселей. Цель стала выше всего роста фигуры.
- **Правки сохраняются сами.** `PresetStore::AutoSaveTick` пишет файлы через 1.5 секунды после последнего изменения (задержка нужна потому, что `SaveAll` перезаписывает все файлы сессии и дёргать диск на каждый сдвиг нельзя). Кнопки «Сохранить пресет» и «Откатить» убраны вместе с `PresetStore::RevertUnsaved`; Undo/Redo и Ctrl+S остались.

### Удалено
- `SettingsData::skipAutoInPresetCells`, `PresetStore::HasPresetForCell`, `PresetStore::HasAuthoredPresetForCell`, `PresetStore::RevertUnsaved`, `EditorMode::QueueRevertPreset` и галочка «Без автоскана в ячейках с пресетом» в обоих интерфейсах.

## [1.1.5] — 2026-12-22
### Тесты
- `TestPresetDataJsonRoundTrip` проверяет сохранение `adopted` через запись/чтение и совместимость со старыми файлами пресетов.

### Исправлено
- **Клик по автоматическому маркеру ничего не делал и ничего не говорил:** поиск под курсором (`FindHoveredMarker`, бывший `FindHoveredPresetId`) пропускал всё, кроме пресетных маркеров, то есть подавляющее большинство маркеров было некликабельно. Теперь находится любой маркер, при наведении он подсвечивается, а клик по авто-маркеру сообщает его FormID и что нужно нажать Capture.
- **Радиус попадания курсора по маркеру** увеличен с 28 до 40 пикселей.
- **«Пустой» клик и клик по нередактируемому маркеру выглядели одинаково** — теперь разные сообщения; текст при попытке удаления больше не говорит про «preset marker» без объяснения, что это.

### Добавлено
- **Клик по авто-маркеру закрепляет его одного (`PresetStore::AdoptAutoMarker`):** маркер становится редактируемым прямо на месте, остальные маркеры ячейки и её автоскан не затрагиваются. Живая ссылка передаётся пресету через `MarkerManager::DetachAutoMarker` + `SpawnOrAdoptPresetMarker`, а не пересоздаётся, поэтому сидящий на маркере НПС остаётся на месте.
- **Признак `adopted` у `PresetEntry`:** такие записи не считаются ручной раскладкой ячейки (`HasAuthoredPresetForCell`), поэтому при `bSkipAutoInPresetCells` закрепление одного маркера больше не глушит автоскан всей ячейки. Флаг сериализуется в JSON пресета; файлы без него читаются как ручные, как и раньше.
- **Живая диагностика директора во вкладке «AI-директор»:** сколько НПС рядом, сколько подходит, сколько приглашено — и главное, почему остальные пропущены (заняты пакетом ИИ / нет маркера в радиусе / нет прямой видимости / не выпал шанс), с подсказкой по преобладающей причине. Счётчики существовали и раньше, но заполнялись и писались только в лог при `bDebugLog`.

## [1.1.4] — 2026-12-21
### Исправлено (полный аудит)
- **Инвертированный знак `Z` для `SIT`-маркеров в 3D-редакторе (4 места):** добавлен общий хелпер `Math::SitSeatZFromMarkerZ(markerZ)` (`markerZ + 34.0`), убравший ошибочное вычитание `34` в `EditorOverlay` (`DrawSceneMarkers`, `DrawPreviewGhost`), `EditorGizmo::RenderAndHandleInput` и `EditorMode::TickCursorMainThread` (бокс, призрак и гизмо раньше рисовались на 68 ед. ниже сиденья). Этот же хелпер использован в `MarkerManager`.
- **Инвертированная стрелка направления для `RAIL`:** в `EditorOverlay::DrawLeanFrame()` и кольце поворота `EditorGizmo` стрелка теперь указывает в сторону лицом к перилам (`-fwd`), как в NIF `RailLeanMarker` (`heading=180°`) и `MenuAndDebugUI`.
- **Гонка данных в `EditorGizmo` между главным и рендер-потоками:** `ResetDrag()` переведён на lock-free `std::atomic<bool> resetRequested_`, а очистка неатомарных полей (`dragId_`, `dragging_`) выполняется строго на рендер-потоке через `ProcessPendingReset()` / `ClearDragState()`.
- **Горячие клавиши редактора и FreeLook / меню / закрытие окна:**
  - Хоткеи `EditorOverlay` теперь срабатывают только при `hasFocus && !freeLook && !io.WantTextInput` (ходьба `W/E/R/F` с зажатым ПКМ больше не переключает инструменты).
  - При `WM_KILLFOCUS` с зажатым ПКМ выставляется `pendingClearFreeLook_` (камера не залипает после Alt+Tab).
  - `ResetOnGameLoad()` вызывает `LockGameControls(false)` до обнуления `disabledControlFlags_`.
  - Оверлей автоматически скрывается при открытых `MainMenu`/`LoadingMenu`/`FaderMenu`/`MapMenu` (и закрывается при входе в главное меню/загрузку в `MainUpdateHook`); перехват ввода в `WndProcHook` учитывает `hideForMenu_`.
  - Исправлено закрытие окна редактора в свёрнутом состоянии (`outCloseRequested = true`).
- **Переполнение стека Undo при перетаскивании слайдеров панели:** `DragFloat3("XYZ")`, `DragFloat("Floor Z")` и `SliderFloat("Yaw°")` в `EditorOverlay` теперь объединяют непрерывное перетаскивание в **1 шаг Undo** через `IsItemActivated()` / `IsItemDeactivatedAfterEdit()`.
- **`EditorMode` (границы экстерьерных ячеек и `Drop to Floor` для `SIT`):** `TickCursorMainThread` передаёт в `NavMeshValidator::FindNearestPoint` целевую ячейку `ResolveTargetCell(...)` вместо ячейки игрока; `DropToFloorMainThread` для `kSit` бросает луч в точку подхода перед сиденьем (`+26 * fwd`), чтобы маркер не запрыгивал на крышку ящика.
- **`IdleDirector` и `MarkerManager`:**
  - `FindNearestFreeMarker` заменён на `FindFreeMarkersInReach(spaceID, npcPos, maxDist, maxDz, 4)` с фильтрацией по координатному пространству (`spaceID`) и перебором до 4 ближайших кандидатов при проверке прямой видимости `IsLineClear()`.
  - Дефолт `fDirectorReach` увеличен с `260` до `400` (`Settings.h` + `config/DynamicSitAndLean.ini`).
  - `MarkerManager::OnLoad` резолвит сохранённые `FormID` через `intfc->ResolveFormID()`.
  - `MarkerManager::EnsureCellCache` пропускает динамические ссылки с нашими базовыми `FURN` (`IsDynamicForm() && IsOurBaseForm(base)`), чтобы «сиротские» рефы не отравляли фильтр ванильной мебели.
- **Синхронизация настроек между `EditorOverlay` и `SKSE Menu Framework`:** в `Settings` добавлен атомарный счётчик `GetVersion()` (инкрементируется в `Apply`/`Load`/`Save`), а `Load()` и `Save()` также выставляют `scanDirty_` при `ScanParamsDiffer`. `MenuAndDebugUI` отслеживает `editVersion` и автоматически подхватывает внешние правки, а кнопки **Reload INI** и **Defaults** уведомляют `PresetStore::OnPlacementModeChanged`.
- **Консистентность `PresetStore`:**
  - `UpdateEntry()` больше не вызывает `UpdatePresetMarkerPose` в режиме `kAutoOnly`.
  - `AddEntry()` и `ApplySnapshotDiff()` очищают авто-маркеры целевой ячейки при `kHybrid && skipAutoInPresetCells`.
  - `SaveAll()` нормализует `sourceFile` одинаково для `working_` и `oldFiles`, сохраняет нормализованные имена обратно в `working_` и удаляет устаревшие файлы только при успешной записи всех новых (`ok == true`).
- **Уменьшен спам лога `SurfaceScanner`:** сообщение `[Scanner] Cell ... settled` выводится только при смене ячейки, изменении счётчиков авто/пресетных маркеров или раз в `15 с`.

### Тесты
- Добавлены проверки `SitSeatZFromMarkerZ` в `TestMathYawRoundTrip` и новый тест `TestSettingsVersionAndScanDirty()`.

## [1.1.3] — 2026-12-21
### Оптимизация
- **Пространственный индекс для проверки расстояний в `IsSpotAllowed`:** вместо линейного прохода по всем активным маркерам (до 256) — равномерная сетка 320 ед. с ключом `(spaceID, gx, gy)`. Индекс перестраивается лениво по `generation_`, которая инкрементируется при любом изменении `markers_`, поэтому рассинхронизироваться не может. Сами проверки расстояний не изменились — сократился только набор кандидатов.
- **Арифметика сетки вынесена в `Math::GridIndex` / `Math::GridRingFor`** и покрыта тестом `TestGridNeighbourhoodCoversRadius` (15309 проверок инварианта полноты на всём диапазоне `fMinMarkerSpacing`).

### Исправлено
- **Ложные отказы «spacing» между координатными пространствами:** проверка расстояния сравнивала координаты со всеми активными маркерами, включая оставшиеся в другом интерьере или ворлдспейсе, где те же x/y означают совсем другое место. Теперь учитываются только маркеры того же пространства.

## [1.1.2] — 2026-12-21
### Исправлено
- **Изменение геометрических настроек теперь применяется сразу (A6):** `Settings::Apply()` сравнивает параметры, влияющие на результат сканирования (`ScanParamsDiffer`), и выставляет флаг, по которому кадровый хук сбрасывает кэш тайлов, кэши ячеек и навмеш-сетки. Раньше новые значения действовали только на ещё не просканированные тайлы и требовали кнопки «Rescan Now».

### Оптимизация
- **`RefreshOccupancy` больше не аллоцирует (B5):** вектор предыдущих занявших стал переиспользуемым членом, имя занявшего присваивается только при реальном изменении, а очищается лишь у действительно свободных маркеров (проход раз в 0.75 с).
- **Убран дублирующий вызов `EnsureNearbyCellCaches` (A6):** при смене ячейки обнулённый cooldown и так запускает ветку обновления кэшей в том же кадре.

### Удалено
- **Мёртвый `UI::Shutdown()` (A6):** вызывать его неоткуда — SKSE не выгружает плагины, а рендер HUD-элемента и так смотрит на `bDebugDraw`.

### Инструменты
- **`tools/re/`:** проверка внутренностей движка по бинарнику (Address Library + RTTI + capstone). Им закрыт пункт A5 аудита: `TESPackage::~TESPackage` освобождает `packLoc` тем же аллокатором, что использует `RE::free()` — утечки нет.

## [1.1.1] — 2026-12-21
### Исправлено
- **Вылет при удалении маркера в 3D-редакторе (`crash-2026-12-21-17-52-03.log`):** `EditorMode::QueueDeleteHoveredOrSelected()` удерживал не-рекурсивный `std::mutex` (`mutex_`) и вызывал `Notify()`, который повторно захватывал тот же мьютекс → `std::system_error` (`resource_deadlock_would_occur`). Аналогичный повторный захват найден и устранён в `DropToFloorMainThread()` и `QueueRevertPreset()`.
- **Унифицированный фикс блокировок в `EditorMode`:** под `toast_` выделен отдельный листовой мьютекс `toastMutex_`, а все задачи `QueueTask()` обёрнуты в `try/catch` с логированием ошибок. Также защищена задача `EditorGizmo::DispatchLiveUpdate()`, чтобы `taskPending_` гарантированно сбрасывался.
- **Гонка данных при чтении маркеров с рендер-потока:** `MarkerManager::GetSnapshot()` теперь возвращает копию потокобезопасного кэша `snapshotCache_` под листовым `snapshotMutex_`, обновляемого через `PublishSnapshotCache()` при всех изменениях `markers_`.
- **Мгновенное обновление панели редактора:** добавлены `RefreshCurrentLocationMainThread()` и `QueueRefreshSnapshot()` — локация, счётчики и список маркеров обновляются сразу после открытия редактора и каждого действия по кнопкам, даже пока курсор находится над окном UI.

## [1.1.0] — 2026-12-21
### Добавлено
- **3 режима размещения (`PlacementMode`):** `Hybrid (Presets + Auto)` (по умолчанию, с опцией `bSkipAutoInPresetCells`), `Auto Only` и `Manual Only (Presets)`. Переключаются как в `SKSE Menu Framework`, так и в окне 3D-редактора с мгновенной синхронизацией загруженных ячеек.
- **Интерактивный 3D-редактор маркеров (Вариант B, по архитектуре `Krypton`):**
  - Новые модули: `EditorInput` (DirectInput-хук `ProcessInputQueue + 0x7B`, `F8` по умолчанию), `EditorMode` (луч из курсора, умная привязка `Sit`/`Wall`/`Rail` к поверхностям, живая проверка `NavMesh`, Pin/Nudge/Wheel/Drop/Snap), `EditorGizmo` (3D-стрелки `X/Y/Z`, плоскость `XY`, свободное перетаскивание и кольцо поворота `Yaw`), `EditorOverlay` (изолированный контекст ImGui на `BSGraphics::Renderer::End + 0x9`, `WndProc`, `ControlMap::ToggleControls`, свободная камера при удержании ПКМ, компактная EN/RU панель).
  - Кнопка **«Зафиксировать авто в пресет»** (`Capture Auto -> Preset`) переводит сгенерированные авто-маркеры текущей ячейки в редактируемый пресет с одним шагом Undo.
- **Пресеты локаций (JSON + SKSE co-save `'PRST'`):**
  - Модули `PresetData` (чистый C++23, `DSL_UNIT_TEST`) и `PresetStore` хранят файлы в `Data\SKSE\Plugins\DynamicSitAndLean\Presets\*.json` с атомарной записью (`.tmp` → `rename`), стабильными `FormSpec` (`"0x...~Mod.esp"`), Undo/Redo (глубина 64) и косейв-маппингом `presetId -> FormID`.
  - Пресетные маркеры (`MarkerSource::kPreset`) защищены от вытеснения автосканером и разделены по счётчикам (`cellAutoCounts_` / `cellPresetCounts_`). При выгрузке ячейки пресетные референсы не удаляются и повторно подхватываются при возврате.
- **Модульные тесты:** добавлены `TestEditorSettingsAndHotkeys()` и `TestPresetDataJsonRoundTrip()`.

### Исправлено и улучшено (диагностика)
- **Убран хрупкий фильтр `Is3DLoaded()` для невидимых `kIsMarker`-мебелей:** заменён на `MarkerManager::IsMarkerRefReady()` (`!IsDeleted() && !IsDisabled() && cell->IsAttached()`) в `FindNearestFreeMarker()` и `IdleDirector`; в первом спавне логируется `has3D`.
- **Ротация лога при запуске:** `src/main.cpp` сохраняет предыдущую сессию в `DynamicSitAndLean.prev.log`.
- **Диагностические сводки при `bDebugLog = 1`:** `IdleDirector` пишет 1-строчную сводку каждые `12 с` (с примерами отклонённых `templateParent`), `SurfaceScanner` — итог при опустошении очереди сканирования ячейки.

### Принятые решения
- **Жёсткая изоляция заголовков ImGui и `SKSEMenuFramework.h`:** `EditorOverlay.h` не содержит ImGui-типов, `EditorGizmo.h` подключается только в `EditorGizmo.cpp`/`EditorOverlay.cpp`, а `SKSEMenuFramework.h` — только в `MenuAndDebugUI.cpp` с `#define ImGui SmfImGui` (устраняет `LNK2005` между variadic `inline`-обёртками SMF и статической `imgui.lib` без правок стороннего заголовка).
- **Рендер без конфликтов:** при открытом `EditorOverlay` HUD-оверлей `SKSEMenuFramework` автоматически пропускает отрисовку; закрытие окна крестиком/Esc выставляет `pendingClose_` для снятия `ControlMap`-блокировки строго на главном потоке.
- **Трамплин расширен до `128` байт** под 3 `write_call<5>` хука (`MainUpdateHook`, `EndFrameHook`, `ProcessInputQueueHook`).

## [1.0.5] — 2026-12-20
### Оптимизация
- **Построение навмеш-сетки снято с кадра первой валидации (`NavMeshValidator::EnqueuePrewarm`/`TickPrewarm`):** `EnsureCellGrid()` строил индекс всей ячейки (тысячи треугольников плюс вставки в бакеты) лениво внутри бюджетируемого цикла сканера, и эта стоимость не учитывалась в `iRayBudgetPerFrame` и складывалась с загрузочным хитчем. Теперь ячейка ставится в очередь по `TESCellFullyLoadedEvent`, а `TickPrewarm()` строит не более одной сетки за кадр; ленивое построение по запросу сохранено как fallback для корректности.
- **`GatherOverlappingAttachedCells()` больше не аллоцирует:** возврат `std::vector<TESObjectCELL*>` заменён на `AttachedCellList` с фиксированной ёмкостью (сетка экстерьера — максимум `5×5` ячеек) и дедупликацией в `TryAdd()`. Функция вызывается из `FindNearestPoint()` и `IsSpotAllowed()` на каждого кандидата, то есть десятки куч-аллокаций в кадр ушли.
- **Кэш счётчиков маркеров по ячейкам (`cellMarkerCounts_` + `CountInCell()`):** `CanAcceptMoreMarkers()`, `CanAcceptOrEvict()` и `TryMakeRoomForSpot()` пересчитывали маркеры ячейки линейным проходом по `markers_`, причём `CanAcceptOrEvict()` — на каждой итерации очереди проб. Счётчики поддерживаются в `SpawnMarker()` и перестраиваются в `RebuildIndex()` (через неё проходят все удаления).
- **Резолв `ActorTypeNPC` один раз (`IdleDirector::ResolveForms()`):** вместо `HasKeywordString("ActorTypeNPC")` для каждого актёра из `highActorHandles` каждые `0.5 с` (строковое сравнение по списку ключевых слов базы и расы) ключевое слово резолвится на `kDataLoaded` по EditorID в `TESDataHandler::GetFormArray<BGSKeyword>()`, а проверка идёт через `Actor::HasKeyword(kw)` (обёртка над виртуальным `HasKeywordHelper`, без Address Library и с тем же набором ключевых слов). При неудачном резолве сохранён старый строковый путь.

## [1.0.4] — 2026-12-20
### Исправлено
- **Ключ тайла по мировым координатам, а не по ячейке игрока (`SurfaceScanner::TileKey`):** в экстерьерах центры тайлов расходятся на `fScanRadius` и часто попадают в соседние ячейки, но записывались под `cellID` игрока. Из-за этого каждое пересечение границы `4096`-сетки обнуляло кэш и заново ставило в очередь всю окрестность (~700 seed-тайлов × до 8 направлений), а `InvalidateTileAt()` при вытеснении маркера бил по другому ключу и такой тайл не пересканировался никогда. Добавлены `SpaceIdOfCell()` (worldspace в экстерьерах, `cellID` в интерьерах), поле `ActiveMarker::spaceID` и `CellDetachInfo` (снимок `cellX`/`cellY` в синке событий), чтобы `OnCellDetached()` чистил тайлы по фактическим границам выгрузившейся ячейки.
- **Тайл считается просканированным только после выполнения проб:** раньше пометка ставилась в момент постановки в очередь, и тайл, чья проба была выброшена отсевом по дистанции (игрок отошёл) или переполнением очереди, больше не обрабатывался — получались «дыры» в покрытии при быстром перемещении. `scannedTiles_` заменён на `tileState_` (`в очереди` / `просканирован`), seed передаёт ключ тайла всем 8 дочерним пробам, и любая выброшенная проба возвращает тайл к повторному сканированию (`ReleaseTile`/`MarkTileDone`).
- **Бюджет лучей теперь ограничивает цепочки валидации:** `iRayBudgetPerFrame` проверялся только на входе в итерацию очереди, а внутри подряд шли SIT → RAIL → WALL, причём `TryValidate*` не прерывались: одна итерация могла потратить до ~130 вызовов `PickObject` при бюджете `24` (превышение впятеро и спайки кадра в плотной геометрии). Цепочка теперь стартует только при запасе под свой худший случай (`kSitChainRays`/`kRailChainRays`/`kWallChainRays`), иначе проба возвращается в начало очереди с маской уже выполненных стадий (`ProbeTask::doneStages`) и доводится в следующем кадре — кандидаты не теряются.
- **`fScanRadius` свыше `3072` теперь действительно покрывается тайлами:** лимит `radiusTiles` поднят с `24` до `32` (= `4096` ед., верхняя граница клампа настройки).

### Оптимизация
- **Троттлинг `UI::PublishSnapshot()` больше не обнуляется генерацией маркеров:** условие `(gen != lastGen) || (timer >= 0.25)` делало заявленные `4 Гц` неработающими — `generation_` растёт почти каждый кадр активного сканирования, так что полный снапшот (копия вектора `ActiveMarker` с тремя `std::string` на элемент плюс `std::map<std::string,int>`) собирался покадрово даже при выключенном оверлее. Теперь генерация только ускоряет обновление внутри окна `[minInterval, maxInterval]` (`0.10..0.20 с` с оверлеем, `0.25..1.0 с` без).
- **`EnqueueTilesAround()`:** `std::sort` всего списка кандидатных тайлов заменён на `std::nth_element` по границе батча (`48`): полный порядок остальных сотен тайлов никогда не использовался.

## [1.0.3] — 2026-12-19
### Исправлено
- **Классификация пакетов ИИ (`IdleDirector::IsSafePackage`):** в Skyrim все реальные пакеты (`5857/5857` в `Skyrim.esm`) имеют `packType == kPackage (18)`, из-за чего прежняя проверка отсеивала 100% НПС (`0` приглашений за 30 минут лога). Добавлен чистый классификатор `ClassifyPackageTemplate()` по `TESCustomPackageData::templateParent` (точные FormID ванильных шаблонов `Sandbox`/`Guard`/`Follow`/`Unsafe` + безопасный fallback по EditorID для модов вроде `AI Overhaul.esp` и спутников).
- **Двухэтапное направление НПС (`IdleDirector`):** удалённый вызов `ActivateRef` больше не используется с дистанции — если НПС дальше `78` ед., назначается временный пеший пакет `kTravel` (`TESPackage::CreatePackage` + `PackageLocation` + `Actor::PutCreatedPackage(pkg, true, true, true)`) с резервированием маркера (`ReserveMarker`), а по подходу (`<= 82` ед.) пакет снимается и вызывается `ActivateRef`. Добавлены проверка `markerRef->Is3DLoaded()`, исправленная точка LOS для `kSit` (`+36` вместо `+24`), защита от повторного выбора уже идущего НПС, тик `0.5 с` и `Reset(bool releaseActors)`.
- **Вытеснение дальних маркеров и пересканирование:** устранена блокировка спавна в городах при достижении лимита `36/64` (`CanAcceptOrEvict` / `TryMakeRoomForSpot`); при выгрузке/вытеснении маркера вызывается `SurfaceScanner::InvalidateTileAt()`, чтобы область снова сканировалась при возврате.
- **Увеличение находок в интерьерах и на объектах соседних ячеек:** более точный луч пола в интерьерах (`+85/-160` вместо `+180/-260`), компактные пробы сиденья (`±12`, `-6`), расширенный `IsPiercableLayer` (`kNonCollidable`, `kPortal`, `kAcousticSpace`, `kActorZone`, `kProjectileZone`, `kDeadBip`, `kCameraSphere`, `kDoorDetection`, `kWard`), рабочий проход анкоров соседних экстерьерных ячеек с привязкой `floorZ` лучом вниз.
- **Кэш `NavMeshValidator` и `OnPostLoadGame`:** пустая сетка больше не кэшируется, пока `cell->GetRuntimeData().navMeshes == nullptr`; в `OnPostLoadGame` исправлен `floorZ = pos.z` и учтены подходящие НПС из `ExtraUsedMarkers`.
- **Логирование занятости:** в `RefreshOccupancy()` добавлен лог `[Markers] Marker ... occupied by ...` при `bDebugLog = 1` (видно и нативный Sandbox).

### Оптимизация
- **`UI::PublishSnapshot(dt, cfg)`:** при выключенном `bDebugDraw` обновление идёт не чаще `4 Гц` или по изменению `MarkerManager::GetGeneration()`; при включённом `bDebugDraw` каждый кадр обновляется только матрица камеры.
- **Порядок проверок в `SurfaceScanner`:** `IsSpotAllowed` (0 лучей) и `NavMeshValidator` перенесены перед тяжёлыми пробами `companion`/`headroom`/`over-rail`/`continuity`, что срезает 50–70% лишних рейкастов.
- **Убраны лишние аллокации и двойной лок:** `RecordReject` переведён на `enum class RejectReason` + `std::array<int, N>`, `PruneRejected` пропускает `statsMutex_` при пустом буфере (`hasRejected_`), `IsBlacklistedName` переписан без `std::string`, в `RayCastSolid` снят внешний `BSReadLockGuard` вокруг `bhkWorld::PickObject()`, а `MarkerManager` использует O(1)-индекс `idToIndex_`.

## [1.0.2] — 2026-12-19
### Добавлено
- **Проверка достижимости по NavMesh (`NavMeshValidator`):** добавлен новый модуль [NavMeshValidator.h](file:///D:/SKSE_dev/DynamicSitAndLean/include/World/NavMeshValidator.h) / [NavMeshValidator.cpp](file:///D:/SKSE_dev/DynamicSitAndLean/src/World/NavMeshValidator.cpp) с 2D-пространственным индексом `NavMeshSpatialGrid` (`256` ед.) поверх `RE::BSNavmesh` загруженных ячеек (с фильтрацией `TriangleFlag::kDeleted` и битых индексов вершин). В `SurfaceScanner` добавлена проверка `ValidateNavMeshReachability()` для `SIT` (`appFloor`), `WALL` и `RAIL` (`stFloor`): отклоняет точки без ближайшего NavMesh в пределах `(maxNavMeshDist, ±42 Z)` (`no_navmesh`), а при смещении от края NavMesh `> 6` ед. проверяет отсутствие забора/стены коротким лучом на высоте `+40` (`navmesh_blocked`).
- **Кросс-ячеечный кэш мебели и дверей в экстерьерах:** общий хелпер `GatherOverlappingAttachedCells()` (переиспользуемый `NavMeshValidator` и `MarkerManager`) собирает все загруженные ячейки `4096`-сетки, перекрывающие радиус запроса. `MarkerManager::IsSpotAllowed` проверяет ванильные `FURN`/`IDLM` и двери во всех перекрывающихся соседних ячейках, а `SurfaceScanner::Update` прогревает соседние кэши через `EnsureNearbyCellCaches()`.
- **Настройки фильтрации (INI + UI EN/RU):** добавлены `bRequireNavMesh` (по умолчанию `1`) и `fMaxNavMeshDist` (по умолчанию `64`, диапазон `16..200`) во вкладку `Filters` (`Фильтры`).
- **Модульные тесты:** добавлен `TestNavMeshGeometryAndGrid()` (наклонные треугольники, рёбра, вершины, вырожденные треугольники, многоуровневые этажи, границы `4096`-сетки и отрицательные координаты ячеек), а также round-trip/clamping проверки новых параметров INI.

### Исправлено
- **Разделены флаги `refsScanned` и `anchorsQueued` в `MarkerManager::CellCache`:** ленивое кэширование соседней ячейки из `IsSpotAllowed` больше не подавляет последующую постановку объектных якорей, а пустые ячейки без мебели/дверей не пересканируются повторно.
- **Лимит `maxMarkersPerCell` в экстерьерах:** в `MarkerManager::SpawnMarker` лимит повторно проверяется на фактической ячейке владения, возвращённой `RE::TES::GetCell(spot.markerPos)`.
- **Инвалидация кэша NavMesh:** `NavMeshValidator::InvalidateCell()` подключён к `DrainPendingCellEvents()`, `NavMeshValidator::Clear()` — к `OnRevert`, `kPostLoadGame`/`kNewGame`, `Rescan Now` и `Clear All`.

## [1.0.1] — 2026-12-19
### Исправлено
- **Вылет при загрузке на AE `1.6.1170` (`EXCEPTION_ACCESS_VIOLATION` по адресу `0x0`):** в `CommonLibSSE-NG-alandtse` метод `RE::Actor::IsInBleedout()` объявлен как `RELOCATION_ID(48461, 0)`. Заменён на безопасные чтения полей структур `BOOL_FLAGS::kInBleedoutAnimation`, `ActorState::GetLifeState() != kAlive` и `ActorState::IsBleedingOut()` (повторный аудит PDB подтверждает `0` прилинкованных символов с нулевым AE ID).
- **Потокобезопасная отложенная обработка событий ячеек (`CellEventSink`):** `TESCellFullyLoadedEvent` и `TESCellAttachDetachEvent` больше не мутируют контейнеры `MarkerManager`/`SurfaceScanner` и не вызывают `DestroyRef` напрямую из колбэков движка — ID ячеек буферизуются под `std::mutex` и безопасно применяются на главном потоке в `MainUpdateHook` (`DrainPendingCellEvents()`).
- **Защита жизненного цикла загрузки (`kPreLoadGame`, `FaderMenu`, `ClearSnapshot`):** добавлена обработка `kPreLoadGame` (приостановка игрового цикла и очистка очереди событий ячеек до `kPostLoadGame`/`kNewGame`; `OnRevert` не блокирует цикл для сценария консольного `coc`), гейт `FaderMenu` для тика мира и 3D-оверлея, `UI::ClearSnapshot()`, grace-пауза `1.5 с` после загрузки, проверка `player->Is3DLoaded() && cell->IsAttached()` и логирование первого активного тика ячейки.
- **Корректная привязка маркеров на границах экстерьерных ячеек:** в `MarkerManager::SpawnMarker` для открытых миров фактическая загруженная ячейка теперь определяется через `RE::TES::GetSingleton()->GetCell(spot.markerPos)` (AE ID `13322`), вместо безусловной передачи ячейки игрока.
- **Безопасное время жизни `NiPointer` и удаление референсов:** `MarkerManager::ResolveMarkerRef` теперь возвращает `RE::NiPointer<RE::TESObjectREFR>`, `DestroyRef` резолвит `ObjectRefHandle` с fallback на `LookupByID`, а перед `SetDelete(true)` в `DestroyRef` и `OnPostLoadGame` проверяется `!ref->IsDisabled()`.
- **Кнопка `Rescan Now`:** добавлен `MarkerManager::InvalidateAllCellCaches()`, вызываемый перед `SurfaceScanner::Reset()`, чтобы повторно ставить в очередь объектные якоря.
- **Инициализация `IdleDirector::NpcTrack`:** добавлен флаг `initialized`, чтобы корректно фиксировать первую позицию NPC (в т.ч. вблизи координат `(0, 0)`).
- **Постоянное исключение последнего собеседника:** проверка `MenuTopicManager::lastSpeaker` теперь срабатывает только при `tm->lastTopicInfo != nullptr`.
- **Снятие регистрации HUD в `SKSEMenuFramework`:** добавлен флаг `hudRegistered`, чтобы корректно отрабатывать валидный `hudId == 0`.
- **Версия проекта:** `CMakeLists.txt` синхронизирован до `VERSION 1.0.1` (`Version.h`, `version.rc`, лог и UI).

## [1.0.0] — 2026-12-18
### Добавлено
- Первая полная версия SKSE-плагина `DynamicSitAndLean` (C++23, `CommonLibSSE-NG`, мульти-рантайм `SE 1.5.97` + `AE 1.6.x`).
- Havok-сканер `SurfaceScanner` с бюджетом лучей на кадр, сеткой тайлов `128` ед. и объектными якорями для отдельно стоящих пропов.
- Строгая геометрическая валидация для `SIT` (`InvisibleChairMarkerF` `0x00037A1E`), `WALL` (`WallLeanMarker` `0x00052FF5`) и `RAIL` (`RailLeanMarker` `0x00070EA1`): высота, уклон/ровность, headroom, проход `minPassageClearance`, вода, двери, ванильная мебель и чёрный список опасных/мебельных объектов.
- Менеджер динамических маркеров `MarkerManager` с отслеживанием занятости и zero-save-bloat сериализацией `'DSAL'/'MRKS'`.
- Гибридный `IdleDirector` (нативный Sandbox + опциональное мягкое приглашение простаивающих НПС через `ActivateRef`).
- Панель настроек (EN/RU, горячее применение, сохранение в INI) и live 3D-дебаг-визуализатор (маркеры и отклонённые пробы) в `SKSE Menu Framework` без DX11-хуков.
- Автономные юнит-тесты `DynamicSitAndLeanTests` (математика, чёрный список, round-trip и клампинг INI).
- Деплой в `dist\SKSE\Plugins\` и, если задана `DSL_DEPLOY_DIR_AE`, в папку мода.

### Принятые решения
- **Без `new RE::ExtraDataList()`:** учтён найденный ранее баг мульти-рантайм заголовка `CommonLibSSE-NG`.
- **Логгер после `SKSE::Init(..., {.log = false})`:** исключена перезапись `DynamicSitAndLean.log`.
- **Рендер 3D-оверлея через `SKSEMenuFramework::RegisterHudElement` + `ImDrawListManager`:** нулевой риск конфликтов с Present/DX11-хуками других модов (`ENB`, `EleriumUI`, `Krypton`, `SKSEMenuFramework`).
- **Потокобезопасные кнопки UI через `AddTask`:** действия `Rescan`/`Clear`/`Invite` выполняются исключительно на главном потоке.
- **Корректный `POST_BUILD`-деплой под `VERBATIM`:** в `CMakeLists.txt` внешние кавычки перенесены на весь токен `"-DVAR=value"` (убраны литеральные внутренние кавычки), а в `cmake/DeployToDir.cmake` добавлен `string(STRIP "${DST_DIR}" DST_DIR)` для безопасного пропуска пустого `DSL_DEPLOY_DIR_SE`.
