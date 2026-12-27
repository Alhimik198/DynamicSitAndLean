@echo off
setlocal

rem Dynamic Sit & Lean build & unit-test script.
rem Env overrides: VCPKG_ROOT, COMMONLIB_SSE_FOLDER, DSL_DEPLOY_DIR_AE, DSL_DEPLOY_DIR_SE, MSVC_TOOLSET
rem Usage: build.bat [clean]

set "SRC_DIR=%~dp0"
if "%SRC_DIR:~-1%"=="\" set "SRC_DIR=%SRC_DIR:~0,-1%"
set "BUILD_DIR=%SRC_DIR%\build"

if not defined VCPKG_ROOT set "VCPKG_ROOT=D:\vcpkg"
if not defined COMMONLIB_SSE_FOLDER set "COMMONLIB_SSE_FOLDER=%SRC_DIR%\..\donors\CommonLibSSE-NG-alandtse"
rem Deploy targets are empty by default: the build only fills dist\SKSE\Plugins.
rem Set DSL_DEPLOY_DIR_AE / DSL_DEPLOY_DIR_SE to a mod folder to copy the DLL there.
if not defined DSL_DEPLOY_DIR_AE set "DSL_DEPLOY_DIR_AE="
if not defined DSL_DEPLOY_DIR_SE set "DSL_DEPLOY_DIR_SE="
if not defined MSVC_TOOLSET set "MSVC_TOOLSET=version=14.44"

if /I "%1"=="clean" (
    if exist "%BUILD_DIR%" rd /s /q "%BUILD_DIR%"
)
if not exist "%BUILD_DIR%" mkdir "%BUILD_DIR%"

echo === Configuring DynamicSitAndLean ===
cmake -B "%BUILD_DIR%" -S "%SRC_DIR%" ^
    -G "Visual Studio 17 2022" -A x64 -T %MSVC_TOOLSET% ^
    -DCMAKE_TOOLCHAIN_FILE="%VCPKG_ROOT%\scripts\buildsystems\vcpkg.cmake" ^
    -DVCPKG_TARGET_TRIPLET="x64-windows-static" ^
    -DVCPKG_MANIFEST_MODE=OFF ^
    -DCMAKE_PREFIX_PATH="%VCPKG_ROOT%\installed\x64-windows-static" ^
    -DCOMMONLIB_SSE_FOLDER="%COMMONLIB_SSE_FOLDER%" ^
    -DDSL_DEPLOY_DIR_AE="%DSL_DEPLOY_DIR_AE%" ^
    -DDSL_DEPLOY_DIR_SE="%DSL_DEPLOY_DIR_SE%"
if errorlevel 1 (
    echo [ERROR] CMake configuration failed.
    exit /b %errorlevel%
)

echo === Building DynamicSitAndLean (Release) ===
cmake --build "%BUILD_DIR%" --config Release -- /m
if errorlevel 1 (
    echo [ERROR] Build failed.
    exit /b %errorlevel%
)

echo === Running Unit Tests ===
"%BUILD_DIR%\Release\DynamicSitAndLeanTests.exe"
if errorlevel 1 (
    echo [ERROR] Unit tests failed.
    exit /b %errorlevel%
)

echo [SUCCESS] DynamicSitAndLean built, tested, and deployed.
exit /b 0
