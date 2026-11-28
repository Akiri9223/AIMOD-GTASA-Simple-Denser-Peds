@echo off
rem Simple Denser Peds build script - calls cl.exe directly
rem (cmake/ninja TryCompile hangs on this machine)
setlocal
call "B:\Visual Studio\cache\VC\Auxiliary\Build\vcvars32.bat" >nul || exit /b 1

set SDK=B:\plugin-sdk-master
set ROOT=%~dp0
cd /d "%ROOT%"
if not exist build mkdir build
if not exist output mkdir output

set CXXFLAGS=/nologo /c /EHsc /std:c++latest /utf-8 /O2 /Ob2 /Oi /MTd /DGTASA /DPLUGIN_SGV_10US /DRW
set INCS=/I"%SDK%\plugin_sa" /I"%SDK%\plugin_sa\game_sa" /I"%SDK%\plugin_sa\game_sa\enums" /I"%SDK%\plugin_sa\game_sa\rw" /I"%SDK%\shared" /I"%SDK%\shared\game" /I"%SDK%\safetyhook" /I"src"

echo [1/3] main.cpp
cl %CXXFLAGS% %INCS% /Fo:build\main.obj src\main.cpp || exit /b 1

echo [2/3] safetyhook.cpp
cl %CXXFLAGS% %INCS% /Fo:build\safetyhook.obj "%SDK%\safetyhook\safetyhook.cpp" || exit /b 1

echo [3/3] Zydis.c
cl /nologo /c /O2 /MTd /I"%SDK%\safetyhook" /Fo:build\Zydis.obj "%SDK%\safetyhook\Zydis.c" || exit /b 1

echo [link] SimpleDenserPeds.asi
cl /nologo /LD /MTd /Fe:output\SimpleDenserPeds.asi build\main.obj build\safetyhook.obj build\Zydis.obj ^
  "%SDK%\output\lib\Plugin_d.lib" "%SDK%\shared\dxsdk\d3dx9.lib" user32.lib gdi32.lib || exit /b 1

echo BUILD OK
endlocal
