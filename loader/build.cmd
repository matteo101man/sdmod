@echo off
rem Build the sdmod loader (dinput8.dll proxy) with MSVC x64. Output: loader\build\dinput8.dll
setlocal
set ROOT=%~dp0
if not exist "%ROOT%build" mkdir "%ROOT%build"
if defined INCLUDE goto :havecl
for %%v in ("%ProgramFiles%\Microsoft Visual Studio\2022\Community" "%ProgramFiles%\Microsoft Visual Studio\2022\Professional" "%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise" "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools") do if exist "%%~v\VC\Auxiliary\Build\vcvars64.bat" (call "%%~v\VC\Auxiliary\Build\vcvars64.bat" >nul & goto :havecl)
echo no MSVC 2022 found & exit /b 1
:havecl
pushd "%ROOT%build"
cl /nologo /LD /O2 /MT /EHsc /std:c++17 /utf-8 /W3 /D_CRT_SECURE_NO_WARNINGS /Fe:dinput8.dll ^
  "%ROOT%src\dllmain.cc" "%ROOT%src\game.cc" "%ROOT%src\log.cc" "%ROOT%src\mods.cc" "%ROOT%src\hooks.cc" "%ROOT%src\content.cc" "%ROOT%src\crash.cc" "%ROOT%src\fastboot.cc" "%ROOT%src\tcguard.cc" "%ROOT%src\tcdb.cc" "%ROOT%src\alias.cc" "%ROOT%src\clipswap.cc" "%ROOT%src\npcspawn.cc" "%ROOT%src\vehweapon.cc" "%ROOT%src\audio.cc" "%ROOT%src\lipsync.cc" "%ROOT%src\vehlhd.cc" "%ROOT%src\spawnmenu.cc" "%ROOT%src\incheon_render.cc" "%ROOT%src\incheon_intro.cc" "%ROOT%src\incheon_gait.cc" "%ROOT%src\incheon_nav.cc" "%ROOT%src\modmenu.cc" "%ROOT%src\modpreview.cc" "%ROOT%src\gore.cc" "%ROOT%src\infantryai.cc" "%ROOT%src\grenade_prop.cc" "%ROOT%src\playervault.cc" "%ROOT%src\expanded_movesets.cc" "%ROOT%src\expanded_movesets_ui.cc" "%ROOT%src\qolfixes.cc" "%ROOT%src\spatch.cc" "%ROOT%src\cut_content.cc" "%ROOT%src\jason.cc" ^
  "%ROOT%third_party\minhook\hook.c" "%ROOT%third_party\minhook\buffer.c" "%ROOT%third_party\minhook\trampoline.c" "%ROOT%third_party\minhook\hde\hde64.c" ^
  /link /DEF:"%ROOT%src\dinput8.def" user32.lib kernel32.lib gdi32.lib gdiplus.lib
set ERR=%ERRORLEVEL%
popd
exit /b %ERR%
