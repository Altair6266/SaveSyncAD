@echo off
setlocal
if not defined VCToolsInstallDir call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
if not exist build mkdir build
cl /nologo /std:c11 /W3 %SX_TEST_CFLAGS% /D_CRT_SECURE_NO_WARNINGS /DSX_NO_ZLIB /Itests/windows /FIcompat.h /Febuild/test_autosync.exe /Fobuild/ tests/test_autosync.c src/core/autosync.c src/core/backup.c src/core/dropbox.c src/core/jsonlite.c src/core/kvstore.c src/core/library.c src/core/hbcatalog.c src/core/sfo.c src/core/zip.c src/core/transfer.c src/core/proto.c src/core/sha256.c src/core/crc32.c src/core/syncstate.c src/core/syncbase.c src/core/transport.c
if errorlevel 1 exit /b 1
build\test_autosync.exe
exit /b %errorlevel%


