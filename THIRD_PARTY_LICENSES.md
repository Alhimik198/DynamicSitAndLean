# Сторонние компоненты

Список того, что входит в готовый `DynamicSitAndLean.dll` или лежит в репозитории.
Проверено по файлам на диске для версии 1.3.3 (27.12.2026).

## Связывается статически в DLL

| Компонент | Версия | Лицензия |
|---|---|---|
| [CommonLibSSE NG (форк alandtse)](https://github.com/alandtse/CommonLibSSE-NG) | 16.12.0 | **GPL-3.0-or-later** с Modding Exception и GPL-3.0 Linking Exception |
| [spdlog](https://github.com/gabime/spdlog) | 1.16.0 | MIT |
| [fmt](https://github.com/fmtlib/fmt) | 12.1.0 | MIT |
| [nlohmann/json](https://github.com/nlohmann/json) | 3.12.0 | MIT |
| [Dear ImGui](https://github.com/ocornut/imgui) | из vcpkg | MIT |
| [SKSEMenuFramework](https://github.com/Ege-Yilmaz/SKSEMenuFramework) | в `extern/`, со своим `LICENSE` | MIT |
| DirectXMath, DirectXTK | из vcpkg | MIT |
| [simpleini](https://github.com/brofield/simpleini) | 4.25 | MIT |
| [toml11](https://github.com/ToruNiina/toml11) | 4.4.0 | MIT |
| [rapidcsv](https://github.com/d99kris/rapidcsv) | 8.90 | BSD-3-Clause |
| Hacker Disassembler Engine 64 (в составе CommonLibSSE) | — | BSD-2-Clause |

Xbyak в этой сборке выключен (`SKSE_SUPPORT_XBYAK OFF`), Catch2 нужен только тестам
самого CommonLibSSE и в DLL не попадает.

## Не входит в DLL

- **SKSE** (Skyrim Script Extender) — не связывается и не распространяется вместе с модом;
  пользователь ставит его сам.
- **Address Library for SKSE Plugins** — `versionlib-*.bin` читается во время работы,
  в репозитории не лежит.
- **Skyrim** и его файлы — проприетарны, в репозитории ничего из них нет.

## Главное обстоятельство

CommonLibSSE NG распространяется под **GPL-3.0-or-later**. Его собственная документация
(`EXCEPTIONS.md`, раздел License в README) говорит прямо: исключения покрывают
взаимодействие с самим Skyrim и с проприетарными SDK драйверов, но **не** код плагинов,
и плагин, статически связанный с библиотекой, образует с ней составное произведение.

Поэтому распространяемый `DynamicSitAndLean.dll` подпадает под условия
GPL-3.0-or-later, включая требование предоставлять исходный код (он открыт:
<https://github.com/Alhimik198/DynamicSitAndLean>). Лицензия на собственный код проекта —
см. `LICENSE`.
