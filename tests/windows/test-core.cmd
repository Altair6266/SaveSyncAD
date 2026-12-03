@echo off
setlocal
if not defined VCToolsInstallDir call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
call tests\windows\test-autosync.cmd
if errorlevel 1 exit /b 1
cl /nologo /std:c11 /W3 %SX_TEST_CFLAGS% /D_CRT_SECURE_NO_WARNINGS /Itests/windows /FIcompat.h /Febuild/test_rows.exe /Fobuild/ tests/test_rows.c src/core/cloudrows.c build/backup.obj build/dropbox.obj build/jsonlite.obj build/kvstore.obj build/library.obj build/hbcatalog.obj build/sfo.obj build/zip.obj build/transfer.obj build/proto.obj build/sha256.obj build/crc32.obj build/syncstate.obj build/syncbase.obj build/transport.obj
if errorlevel 1 exit /b 1
build\test_rows.exe
if errorlevel 1 exit /b 1
cl /nologo /std:c11 /W3 %SX_TEST_CFLAGS% /D_CRT_SECURE_NO_WARNINGS /Itests/windows /FIcompat.h /Febuild/test_homebrew.exe /Fobuild/ tests/test_homebrew.c build/backup.obj build/dropbox.obj build/jsonlite.obj build/kvstore.obj build/library.obj build/hbcatalog.obj build/sfo.obj build/zip.obj build/transfer.obj build/proto.obj build/sha256.obj build/crc32.obj build/syncstate.obj build/syncbase.obj build/transport.obj
if errorlevel 1 exit /b 1
build\test_homebrew.exe
if errorlevel 1 exit /b 1
cl /nologo /std:c11 /W3 %SX_TEST_CFLAGS% /D_CRT_SECURE_NO_WARNINGS /Febuild/test_json.exe /Fobuild/ tests/test_json.c src/core/jsonlite.c
if errorlevel 1 exit /b 1
build\test_json.exe
if errorlevel 1 exit /b 1
call tests\windows\test-vcurl.cmd
exit /b %errorlevel%

