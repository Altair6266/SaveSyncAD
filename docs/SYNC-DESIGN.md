# Save SyncAD: sync model and Dropbox layout (draft)

## Per-game status (core/syncstate.c, tested on PC)

Three versions of a save are compared by content hash (sx_tree_hash):
local, remote (peer console or cloud) and base (what both had at the last
successful sync, stored locally).

| Status       | Meaning                                        | Auto action          |
|--------------|------------------------------------------------|----------------------|
| Synced       | local == remote                                | none                 |
| Upload       | only local changed since base                  | push                 |
| Download     | only remote changed since base                 | back up local, pull  |
| Not uploaded | exists only here                               | push                 |
| Cloud only   | exists only remotely                           | none (user decides)  |
| Conflict     | both changed, or never synced and they differ  | NEVER automatic      |

Timestamps are shown as a hint only (unreliable on encrypted saves).

## Marking games for auto-sync

A per-game flag in ux0:data/SaveSyncAD/config.ini. At start-up the app runs
the sync for marked games only:
- Dropbox: if Wi-Fi is up, list the remote folder, compute statuses, push /
  pull as the table says.
- Ad-Hoc: both consoles connect, exchange manifests (title id, hash, device,
  mtime) of their marked games, then transfer in the needed direction(s).
Before any pull the current local save is backed up to
ux0:data/SaveSyncAD/backups/ (NOT next to the real saves).

## Dropbox layout (App folder access)

Dropbox creates  Apps/<name of the Dropbox app>/  by itself ("Приложения" in a
Russian Dropbox). With the Dropbox app registered as "VitaSyncAD":

    Apps/VitaSyncAD/
      PCSB00079/
        2026-11-04_05-52-41_<device>.zip   one file per backup (any can be
        2026-11-03_21-10-02_<device>.zip   chosen for download in the UI)
        latest.json                        hash, device, time, mode, title

Keep the last N backups per game (configurable). Listing the folder gives
the "choose a backup to download" screen.

## Authentication (as 3DSync does it)

User registers a Dropbox app (App folder), runs a small local configurator
page once (OAuth with PKCE, no server needed), and puts the resulting
config (app key + refresh token) into ux0:data/SaveSyncAD/config.ini. The app
exchanges the refresh token for short-lived access tokens at runtime.
(Dropbox API details to be verified when implementing.)

## HTTPS on the Vita

The Vita's built-in root certificates are old; the save-sync project
documents that iTLS-Enso is needed for modern HTTPS servers. iTLS-Enso is a
documented REQUIREMENT of the Dropbox feature (see README.md); it is present
on the developer's consoles. A small HTTPS probe still comes before the
Dropbox client, to confirm the TLS handshake with api.dropboxapi.com.
