# Host build: core library + tests (run on a PC; the Vita build comes later).
CC      ?= gcc
CFLAGS  ?= -std=gnu11 -Wall -Wextra -g -fsanitize=address,undefined
CORE    := $(wildcard src/core/*.c)

test: build/test_transfer build/test_sync build/test_session build/test_library build/test_members build/test_zip build/test_backup build/test_json build/test_http1 build/test_dropbox build/test_rows build/test_autosync build/test_vcurl build/test_homebrew
	./build/test_transfer
	./build/test_sync
	./build/test_library
	./build/test_members
	./build/test_zip
	./build/test_backup
	./build/test_json
	./build/test_http1
	./build/test_dropbox
	./build/test_rows
	./build/test_session
	./build/test_autosync
	./build/test_vcurl
	./build/test_homebrew

build/test_homebrew: $(CORE) tests/test_homebrew.c $(wildcard src/core/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_homebrew.c -o $@ -pthread -lz

build/test_vcurl: src/vita/vcurl.c src/vita/vcurl.h tests/test_vcurl.c tests/fakecurl/curl/curl.h
	@mkdir -p build
	$(CC) $(CFLAGS) -Itests/fakecurl src/vita/vcurl.c tests/test_vcurl.c -o $@

build/test_autosync: $(CORE) tests/test_autosync.c $(wildcard src/core/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_autosync.c -o $@ -pthread -lz

build/test_rows: $(CORE) tests/test_rows.c $(wildcard src/core/*.h) src/vita/vcurl.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_rows.c -o $@ -pthread -lz

build/test_dropbox: $(CORE) tests/test_dropbox.c $(wildcard src/core/*.h) src/vita/vcurl.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_dropbox.c -o $@ -pthread -lz

build/test_http1: $(CORE) tests/test_http1.c $(wildcard src/core/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_http1.c -o $@ -pthread -lz

build/test_json: $(CORE) tests/test_json.c $(wildcard src/core/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_json.c -o $@ -pthread -lz

build/test_backup: $(CORE) tests/test_backup.c $(wildcard src/core/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_backup.c -o $@ -pthread -lz

build/test_zip: $(CORE) tests/test_zip.c $(wildcard src/core/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_zip.c -o $@ -pthread -lz

build/test_members: $(CORE) tests/test_members.c $(wildcard src/core/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_members.c -o $@ -pthread -lz

build/test_library: $(CORE) tests/test_library.c $(wildcard src/core/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_library.c -o $@ -pthread -lz

build/test_session: $(CORE) tests/test_session.c $(wildcard src/core/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_session.c -o $@ -pthread -lz

build/test_sync: $(CORE) tests/test_sync.c $(wildcard src/core/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_sync.c -o $@ -pthread -lz

build/test_transfer: $(CORE) tests/test_transfer.c $(wildcard src/core/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CORE) tests/test_transfer.c -o $@ -pthread -lz

clean:
	rm -rf build
.PHONY: test clean
