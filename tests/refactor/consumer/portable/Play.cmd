@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "SHOP_OLDCP="
for /f "tokens=2 delims=:" %%C in ('chcp') do set "SHOP_OLDCP=%%C"
chcp 65001 >nul
set "SHOP_OUTPUT="
set "SHOP_WAIT=yes"
set "SHOP_RUNTIME="
set "SHOP_OFFLINE=0"
set "SHOP_EXIT=1"
if "%~1"=="" goto files
set "SHOP_WAIT="
if /i not "%~1"=="--out" goto usage
if "%~2"=="" goto usage
if not "%~3"=="" goto usage
set "SHOP_OUTPUT=%~f2"
if exist "%SHOP_OUTPUT%" goto existing

:files
for %%F in (Counter.dll Counter.deps.json Counter.runtimeconfig.json Game.Types.dll Nova.Assets.dll Nova.Ui.dll Nova.Composition.dll Nova.Effects.dll Nova.SceneAssets.dll Nova.Scene.dll Nova.Language.dll NovaCounter.dll NovaGlyphs.dll NovaEffects.dll NovaUiBinding.dll NovaDirectPreview.dll) do if not exist "%~dp0app\%%F" goto missing
if not exist "%~dp0project\nova.project.json" goto missing
set "DOTNET_MULTILEVEL_LOOKUP=0"
set "DOTNET_CLI_TELEMETRY_OPTOUT=1"
if "%SHOP_OFFLINE%"=="1" goto bundled
if defined STARLIGHT_DOTNET10 goto custom
set "SHOP_CANDIDATE=%~dp0runtime"
call :probe
set "SHOP_CANDIDATE=%ProgramFiles%\dotnet"
call :probe
set "SHOP_CANDIDATE=%LOCALAPPDATA%\NovaEngine\dotnet-10.0.405"
call :probe
if not defined SHOP_RUNTIME goto noruntime
goto launch

:bundled
set "SHOP_CANDIDATE=%~dp0runtime"
for %%F in (LICENSE.txt ThirdPartyNotices.txt host\fxr\10.0.16\hostfxr.dll shared\Microsoft.NETCore.App\10.0.16\coreclr.dll) do if not exist "%SHOP_CANDIDATE%\%%F" goto damaged
call :probe
if not defined SHOP_RUNTIME goto damaged
goto launch

:custom
set "SHOP_CANDIDATE=%STARLIGHT_DOTNET10%"
call :probe
if not defined SHOP_RUNTIME goto noruntime

:launch
set "DOTNET_ROOT=%SHOP_RUNTIME%"
set "DOTNET_ROOT_X64=%SHOP_RUNTIME%"
pushd "%~dp0app" || goto missing
if defined SHOP_OUTPUT goto replay
"%SHOP_RUNTIME%\dotnet.exe" Counter.dll --play --input "%~dp0project"
goto returned

:replay
"%SHOP_RUNTIME%\dotnet.exe" Counter.dll --play --input "%~dp0project" --out "%SHOP_OUTPUT%"

:returned
set "SHOP_EXIT=%ERRORLEVEL%"
popd
if "%SHOP_EXIT%"=="0" goto done
call :message Launch
goto error

:probe
if defined SHOP_RUNTIME exit /b 0
if not exist "%SHOP_CANDIDATE%\dotnet.exe" exit /b 0
"%SHOP_CANDIDATE%\dotnet.exe" --list-runtimes 2>nul | "%SystemRoot%\System32\findstr.exe" /L /B /C:"Microsoft.NETCore.App 10.0." >nul
if errorlevel 1 exit /b 0
for %%D in ("%SHOP_CANDIDATE%") do set "SHOP_RUNTIME=%%~fD"
exit /b 0

:usage
call :message Input
goto error

:missing
call :message Missing
goto error

:existing
call :message Target
goto error

:damaged
call :message Damaged
goto error

:noruntime
call :message Runtime
goto error

:message
"%SystemRoot%\System32\findstr.exe" /L /B /C:"%1  " "%~dp0messages.txt"
if errorlevel 1 echo %1 - Check the full extracted folder and .NET 10 x64 runtime.
exit /b 0

:error
if not defined SHOP_WAIT goto done
call :message Wait
pause >nul

:done
if defined SHOP_OLDCP chcp %SHOP_OLDCP% >nul
endlocal & exit /b %SHOP_EXIT%
