# Dropbox probe (version 02.02)

Checks on a real console that HTTPS to Dropbox works through libcurl (built with OpenSSL; our own TLS, our own
certificate list) and runs the whole Dropbox round trip the app will need. Touches only
ux0:data/SaveSyncAD/ and a folder "probe" inside your Dropbox app folder (deleted at the end).

## 1. Sign-in file (once; skip if you already did it)

Follow docs/DROPBOX.md: set the Permissions of the Dropbox app, open tools/dropbox_setup.html on a PC or
phone, get dropbox.ini and copy it to `ux0:data/SaveSyncAD/dropbox.ini`. Without that file the probe
still tests HTTPS (parts T and A).

## 2. Build (run from the PROJECT ROOT, the folder with dbprobe/ and src/)

    docker run --rm -v "%cd%":/work -w /work/dbprobe vitasdk/vitasdk sh -c "rm -rf build && mkdir -p build && cd build && cmake .. && make"

The cmake output has the lines "curl libraries: ..." and "pthread libraries: ...". If the link step fails,
send those lines and the last 30 lines of the output. (A first attempt failed with undefined references to
sched_yield and pthread_*: the pthread library was missing; it is added now.) Result: dbprobe/build/savesyncad_dbprobe.vpk.
Install with VitaShell (it needs no extended permissions).

## 3. Run

The console must be connected to your normal Wi-Fi (router, internet), NOT in Ad-Hoc mode. Start the app
and wait for the "SUMMARY" line (the first HTTPS request is slow: it loads the certificate list).

## What the log shows

- the first lines: libcurl's version and its TLS backend (it should say OpenSSL), whether https is
  supported, and the size of the bundled certificate list;
- `C`: the certificate list, checked by OpenSSL itself: does the file load the way libcurl loads it,
  how many of the certificates parse, the exact OpenSSL error text if not. If the full list does not
  load, the probe switches to a SHORT list (cacert_small.pem, 24 common roots) for the tests below and says so;
- `T`: plain HTTP, google.com, github.com (github failed with the console's own SSL: its root is missing there);
- `A`: the Dropbox servers. HTTP 400 / 401 from the token and content servers is GOOD here: the secure
  connection worked and the request was deliberately bogus. A failed line shows libcurl's own text for the
  TLS / certificate problem;
- `B`: token refresh (the rights are listed), account name, listing, a small file there and back, a 3 MiB
  file streamed from / to the memory card with speed and an SHA-256 check, delete.

Send ux0:data/SaveSyncAD/dbprobe.log. No token is written to it.
