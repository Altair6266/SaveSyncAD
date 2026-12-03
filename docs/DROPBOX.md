# Dropbox

Status: the probe passed on a console (HTTPS, sign-in, listing, upload, download, delete). The client is written
and tested on PC; the app shows the connection state. Cloud lists and upload / download buttons are next.

| Piece                                        | State                                                        |
|----------------------------------------------|--------------------------------------------------------------|
| tools/dropbox_setup.html (sign-in)           | works (used for the probe); PKCE code verified (RFC 7636)    |
| vita/vcurl (HTTPS via libcurl + OpenSSL)     | WORKS on the console (probe 02.02): TLS, streamed files      |
| dbprobe 02.02                                | all steps passed: token, account, list, 3 MiB up/down, delete |
| core/jsonlite, core/http1                    | tested on PC (http1 is kept but currently unused)            |
| core/dropbox (client, injected transport)    | tested on PC against a fake Dropbox (incl. 4000 chaos ops)   |
| the app: Dropbox status in the top bar       | WORKS on the console (the account name is shown)             |
| core/cloudrows (local + cloud list merge)    | tested on PC                                                 |
| the app: cloud copies, upload / download / delete | written; NOT yet run on a console (see app/README.md)  |

## The Dropbox app (maintainer setup only)

Ordinary users do not need to create an app or visit the developer console. They
authorize the existing Save SyncAD app using the sign-in page below. This section
documents the configuration for the maintainer of the shared Dropbox app.

- Name **VitaSyncAD**, type **Scoped access**, access **App folder**. Dropbox then creates
  `Apps/VitaSyncAD/` ("Приложения/VitaSyncAD") in your Dropbox by itself.
- Permissions tab: `account_info.read`, `files.metadata.read`, `files.content.read`,
  `files.content.write`, then **Submit** (before signing in: the key only gets the
  rights that are on at that moment).
- App key (public): utg52ylj48j3176.

## Signing in

No browser on the console and no server: open tools/dropbox_setup.html on a PC or phone,
follow the 3 steps (open Dropbox, paste the one-time code, download dropbox.ini) and
put the file at `ux0:data/SaveSyncAD/dropbox.ini`. It holds the app key and a refresh
token (OAuth 2, PKCE, no app secret). The app turns the refresh token into short-lived
access tokens by itself. Keep the file private; access can be revoked in Dropbox:
Settings > Security > Apps.

The page opens in English and has EN / RU / UA / JP language buttons. Switching
languages preserves the pasted authorization code and generated INI file. The
public app key is fixed in the page's `APP_KEY` constant; it is not an editable
field and is not an app secret. Step 0 explains the requested permissions and the
app-folder access boundary instead of asking users to configure a Dropbox app.

Offline page checks (Node.js, no dependencies or Dropbox requests):

```sh
node tests/test_dropbox_setup.cjs
```

These cover translations, state preservation, PKCE with WebCrypto and the SHA-256
fallback, INI generation, download/copy and error handling using fake API replies.
They do not replace a real sign-in check in the user's browser.

## Layout in Dropbox

    Apps/VitaSyncAD/<ID of the game>/<YYYYMMDD-HHMMSS>.zip

The same archives that are sent over Ad-Hoc (see BACKUPS.md).

## Calls the client needs (checked by dbprobe)

| What                | Call                                                              |
|---------------------|-------------------------------------------------------------------|
| access token        | POST api.dropboxapi.com/oauth2/token (grant_type=refresh_token)   |
| account name        | POST /2/users/get_current_account (no body, no Content-Type)      |
| list a folder       | POST /2/files/list_folder {"path": ""} (the app folder's root)    |
| upload              | POST content.dropboxapi.com/2/files/upload, Dropbox-API-Arg header |
| download            | POST content.dropboxapi.com/2/files/download, Dropbox-API-Arg header |
| delete              | POST /2/files/delete_v2                                           |

Open points (to verify when the client is written): the size limit of a single upload
and the upload-session calls for bigger archives (sceHttpSendRequest takes the whole
body from memory at once), rate limits, and what happens when the Wi-Fi drops in the
middle of a transfer.

## HTTPS on the Vita: what was found, and the decision

Run 1: every request failed at once with 0x80435001 ("SSL before init"): `sceSslInit` was missing (fixed).
Run 2: TLS handshake failure, 0x80435061, with certificate checks on.
Run 3 (the TLS matrix), on a console with iTLS-Enso (SKGleba; it adds TLS 1.2 with the SSL module of
firmware 3.73 and newer root certificates, and for apps it needs Enso):
- plain HTTP works (Wi-Fi and DNS are fine); the system store has 47 certificates;
- google.com over HTTPS works;
- github.com fails: 0x80435060 "certificate not accepted", detail 0x20 = UNKNOWN_CA (its root is not in the 47);
- all three Dropbox hosts fail with 0x80435061 "TLS handshake failed", NOT a certificate error: Dropbox's
  TLS settings are stricter than what that SSL negotiates (likely cipher suites; not proven);
- the console refuses to switch server verification off (0x8043506b): no bypass, and none is wanted.

DECISION: the Dropbox feature does not use the console's system SSL. It uses libcurl, which in the vitasdk
image is built with OpenSSL (curl-config --static-libs reports: libcurl.a ... -lssl -lcrypto -lz -lzstd;
mbedTLS libraries are present too but libcurl does not use them), with TLS 1.2 as the minimum, SNI, and
certificate checks against Mozilla's root list that ships inside the app
(cacert.pem, read as app0:cacert.pem). This is the same approach as save-sync (rustls + its own cacert.pem)
and does not depend on iTLS-Enso or any other plugin.

First run of the libcurl probe on a console (version 02.00 after the pthread fix): libcurl 8.17.0 with
OpenSSL 1.1.1t starts fine and plain HTTP works, but every HTTPS request fails with curl error 77,
"error adding trust anchors from locations: CAfile: app0:cacert.pem" after about 2.8 s: OpenSSL could not load
the bundled certificate list (the file itself was found, 180023 bytes). The cause is not known yet:
a certificate in the list that OpenSSL cannot parse, running out of memory, or something about the file
access. Probe 02.02 asks OpenSSL directly (section C of the log: the exact error text, how many of the 119
certificates parse and where it stops), hands the list to libcurl from memory (a blob, which tolerates one
odd certificate), and has a short list of 24 common roots (32 KB, cacert_small.pem) to fall back to.

Consequences:
- about 180 KB of certificates in the VPK (119 roots, Mozilla's list via Ubuntu's ca-certificates);
  the list ages: refresh it with app releases;
- libcurl streams request and answer bodies from / to FILES, so a big backup archive need not fit in memory
  (sceHttpSendRequest took the whole body from memory);
- parsing the certificate list takes time at the first TLS connection (the probe logs how long);
- which libraries libcurl needs is read from curl-config in the CMake file; the pthread library must be
  linked after them (libcurl uses sched_yield, OpenSSL uses pthread_*). The first build attempt failed
  exactly there: undefined references to sched_yield / pthread_*.

Ad-Hoc and ordinary Wi-Fi cannot be used at the same time (the console leaves the router during an
Ad-Hoc session): they are used one after the other.

## What the probe on the console showed (version 02.02)

- The full list of 119 roots could NOT be loaded: OpenSSL ran out of memory ("malloc failure") after 93
  certificates. The default heap of the app is too small. The app now asks for 48 MB (`_newlib_heap_size_user`).
- The short list (24 common roots, 32 KB, cacert_small.pem) loads in 0.2 s and is enough for Dropbox, google.com and
  github.com. It is what the app ships (a smaller trust list is also the safer one). A newer list can be put at
  ux0:data/SaveSyncAD/cacert.pem: it is used instead of the bundled one.
- Every request takes 0.7 - 1.7 s (a new TLS connection each time). Speed on that Wi-Fi: upload about 400 KiB/s,
  download about 650 KiB/s.
- The account name came back, the listing, a small file and a 3 MiB file (streamed from / to the memory card,
  SHA-256 identical) and the delete all worked. The token answer has no "scope" field: normal for a refresh.
- www.dropbox.com answers 429 to this client: irrelevant, the API hosts are what we use.

## The client (core/dropbox)

Sign-in from dropbox.ini, renews the access token 5 minutes before it expires, and once more if the server says it
expired; refuses a bad key and a missing file with clear states: not set up / offline / sign-in expired /
connected (with the account name) / error. Calls: list a folder (paged; a missing folder is an empty list), upload
(streamed from a file, never overwrites, refuses files over 140 MiB), download (streamed to a file; the error text is
never left behind as a file), delete. Only plain ASCII paths go into the Dropbox-API-Arg header; quotes and
backslashes are escaped so a name cannot add fields. Blocking: call it from a worker thread.

## In the app

At start, after the saves are listed, the app connects in the background (thread "dropbox"). The top bar shows:
"Dropbox: connecting" / "Dropbox: <account name>" (green) / "not set up" / "offline" / "sign in again".
Select > "Reconnect Dropbox" tries again (it also reports the reason). Dropbox needs the ordinary Wi-Fi: while an
Ad-Hoc session is on, it waits. After an Ad-Hoc session it may stay offline until you press Reconnect (whether the
console rejoins the router by itself inside the app is not verified).

## Next steps
1. Try the cloud list, upload, download and delete in the app (app/README.md).
2. Keep one TLS connection for several calls (every call currently opens a new one: 0.7 - 1.7 s each).
3. Auto-sync of the marked games using the sync decision logic (core/syncstate).
