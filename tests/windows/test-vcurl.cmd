@echo off
setlocal
if not defined VCToolsInstallDir call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
if not exist build mkdir build
cl /nologo /std:c11 /W3 %SX_TEST_CFLAGS% /D_CRT_SECURE_NO_WARNINGS /Itests/fakecurl /Febuild/test_vcurl.exe /Fobuild/ tests/test_vcurl.c src/vita/vcurl.c
if errorlevel 1 exit /b 1
build\test_vcurl.exe
exit /b %errorlevel%
