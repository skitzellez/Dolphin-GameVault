@echo off
rem Copyright (c) 2026 Skitzelles - part of Dolphin for Game Vault. GPL-2.0-or-later.
rem Compiles the AI Enhance shaders into VideoCommon\GvEnhance\Shaders.h and builds the PC test program in out\
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
set E=..\..\..\Source\Core\VideoCommon\GvEnhance
if not exist out mkdir out
fxc /nologo /T cs_5_0 /O3 /E main /Vn g_gv_conv /Fh out\conv.h conv.hlsl >nul || exit /b 1
fxc /nologo /T cs_5_0 /O3 /E main /Vn g_gv_final /Fh out\final.h final.hlsl >nul || exit /b 1
(echo // Made by Tools/GameVault/enhance/build.bat from conv.hlsl and final.hlsl - do not edit by hand.& echo // SPDX-License-Identifier: GPL-2.0-or-later& echo #pragma once& echo #include ^<windows.h^>) > %E%\Shaders.h
type out\conv.h >> %E%\Shaders.h
type out\final.h >> %E%\Shaders.h
cl /nologo /std:c++20 /EHsc /O2 /W4 /wd4100 /MD /DNOMINMAX /D_SILENCE_ALL_CXX20_DEPRECATION_WARNINGS /I..\..\..\Source\Core /Fo:out\ /Fe:out\test.exe test.cpp %E%\Engine.cpp %E%\Gpu.cpp %E%\Dxt.cpp %E%\Model.cpp ole32.lib windowscodecs.lib || exit /b 1
