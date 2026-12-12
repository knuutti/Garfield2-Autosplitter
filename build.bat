@echo off
setlocal
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist obj mkdir obj
rc /nologo /fo obj\autosplitter.res autosplitter.rc || exit /b 1
cl /nologo /O2 /MT /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS /Foobj\ autosplitter.cpp obj\autosplitter.res /Fe:Garfield2Autosplitter.exe /link /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /MANIFEST:EMBED user32.lib kernel32.lib gdi32.lib comctl32.lib winmm.lib || exit /b 1
echo BUILD OK
