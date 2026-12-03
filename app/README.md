# Save SyncAD, stage 6 (library, backups, Ad-Hoc transfer, Dropbox)

Browse the saves on this console, keep dated backups of each game (like
Checkpoint on the 3DS), restore them, sync marked games through Dropbox, and send backups to another console over Ad-Hoc. See docs/CHANGES-0.65.md and docs/HOMEBREW-SAVES.md for the current source changes, save profiles and validation limits.

## Build (run from the PROJECT ROOT, the folder that contains app/, src/ and e2e/)

GitHub can build the VPK directly on Ubuntu with VitaSDK, without Docker:
**Actions > Build VPK > Run workflow**, then download the resulting artifact.
For repository setup and publishing the Dropbox HTML through Pages, see
[GitHub instructions](../docs/GITHUB.md).

PowerShell (quote the full bind mount, including paths with spaces):

    docker run --rm -v "${PWD}:/work" -w /work/app vitasdk/vitasdk sh -c "rm -rf build && mkdir -p build && cd build && cmake .. && make"

Windows cmd:

    docker run --rm -v "%cd%":/work -w /work/app vitasdk/vitasdk sh -c "mkdir -p build && cd build && cmake .. && make"

Result: app/build/savesyncad.vpk. Install it with VitaShell and accept the
"extended permissions" prompt (the app reads ux0:user/00/savedata).

## Every start scans

An animated screen shows each tab being scanned and how many saves were found.
Select > Rescan saves repeats it without restarting.

## Tabs (L / R)

- **Vita**: official games only (ids PCSA..PCSI), including game-card saves.
- **Homebrew**: automatic save discovery is restricted to ux0:data. Bundled
  profiles select known save locations; other apps use folders matching their ID
  or title. The local category catalog hides utilities and emulators by default,
  with an explicit exception for DSVita. Hide this app / Hidden apps override
  that choice. The catalog is bundled and never downloaded on the console.
- **PSP** (Adrenaline) and **RetroArch**.

## Backups (right panel, bottom)

The list is always shown for the selected game: "+ New backup" and the dated
archives, newest first, `AUTO` marks the automatic ones. Press X on a game to
move into the list, then Up / Down, X creates or restores (it asks first; the
current save is backed up first, so a restore can be undone), Triangle deletes,
O goes back to the games. Creating and restoring run in the background with a
spinner. A large homebrew folder asks for confirmation before it is packed.

Files: ux0:data/SaveSyncAD/backups/<ID>/YYYYMMDD-HHMMSS.zip (standard ZIP).
See docs/BACKUPS.md.

## Ad-Hoc transfer (two consoles, no router)

1. On BOTH consoles: Select > **Connect Ad-Hoc**, then pass the system dialog (the same
   way as in the e2e test: choose to connect). The top bar shows
   "Ad-Hoc: searching..." and then "Ad-Hoc: <name of the other console>" with a green dot.
2. **Send**: select a game, X (into the backup list), pick an archive, **Square**.
   "+ New backup" + Square makes a fresh backup and sends it.
3. **Receive**: the other console shows "Incoming backup" with three choices:
   X receive and restore (the current save is backed up first), Square receive only
   (the archive is kept in the backups list), O decline.
   The archive is kept on the receiving console in both cases.
4. A progress card shows the transfer (O cancels it; that ends the connection).
5. Select > **Disconnect Ad-Hoc** ends the session.

Both consoles must run this app (same title id). Vita saves are sent as they are
(raw): they work between consoles of the same PSN account and for some games across
accounts; the cross-account mode is not written yet.

## Dropbox

Setup once: docs/DROPBOX.md (Dropbox app permissions, tools/dropbox_setup.html, then copy the dropbox.ini it makes
to `ux0:data/SaveSyncAD/dropbox.ini`). The console needs the ordinary Wi-Fi with internet.

When the app starts, it connects in the background and the top bar shows the state:
"Dropbox: connecting" (amber), "Dropbox: <your account name>" (green), "not set up", "offline",
"sign in again" (the key was revoked: repeat the setup). **Select > Reconnect Dropbox** tries again and tells the
reason when it fails. While an Ad-Hoc session is on, Dropbox waits (the console cannot use both).

### Cloud copies in the backup list

Open the list of a game (X on it) while the chip is green: the app reads the game's Dropbox folder in the
background ("Dropbox: loading..."). Archives that are in Dropbox carry a **DB** badge: green = also on this
console, blue = only in Dropbox (its date is shown in blue). The keys depend on the selected row (the bottom line
always tells them):

| Row                              | X                       | Square             | L / R / Triangle                                  |
|----------------------------------|-------------------------|--------------------|---------------------------------------------------|
| + New backup                     | create                  | create + send (Ad-Hoc) | Triangle: create + upload to Dropbox          |
| on this console only             | restore                 | send (Ad-Hoc)      | **L**: upload to Dropbox, Triangle: delete        |
| on this console and in Dropbox   | restore                 | send (Ad-Hoc)      | Triangle: delete (local only), **R**: delete from Dropbox |
| only in Dropbox                  | download + restore      | download           | **R**: delete from Dropbox                        |

Uploads and downloads show a progress card (O cancels; cancelling does not disconnect). A downloaded archive is
checked (it must be a valid backup of that very game) and kept in the backups list; "download + restore" then
restores it, after backing up the current save (auto). Restoring and deleting ask first. An archive that is
already in Dropbox is not uploaded twice. Dropbox and Ad-Hoc exclude each other (the console cannot use both).

A newer certificate list can be put at `ux0:data/SaveSyncAD/cacert.pem` (it is used instead of the bundled one).

### Optional: unzip backups in Dropbox

Save SyncAD keeps using ZIP for uploads, downloads and restoration. If you want
ordinary folders for browsing or exporting saves on a PC, you can configure
Dropbox's own **Unzip files** automation on dropbox.com:

1. Open the game's backup folder, `Apps/VitaSyncAD/<game ID>/`.
2. Open its settings, choose **Organize > Add automation**, select **Unzip files**
   and save the rule.
3. Try a copy of a backup first and check where the extracted files appear and
   that the original ZIP is retained.

Keep the original ZIP filenames, locations and sync metadata intact. If your rule
removes or moves its source, use it only on copies in a separate folder. Extracted
files are additional copies: changing them does not update Vita saves or the ZIP,
and Save SyncAD does not restore directly from those folders. This workflow has
not been tested with the user's Dropbox account.

Setup reference: [Dropbox automation options](https://help.dropbox.com/organize/dropbox-automations).

## Other files

- Settings: ux0:data/SaveSyncAD/config.ini ("mark.<ID>=1", "hide.<ID>=0/1",
  "device.name=...", "hb.<ID>.*" optional homebrew profiles).
- Log: ux0:data/SaveSyncAD/app.log. "icon load FAILED" / "candidate #n worked" /
  "none of n candidates" / "no icon file found" explain every missing icon.

## What to report (Dropbox status)

Cloud: open a game with a backup, press L on it (upload), watch the card and the DB badge appear; then delete
the local copy (Triangle) and use the blue DB row (X: download + restore); finally R deletes it from Dropbox. Tell me
what felt wrong or slow. Does the chip turn green with your name? How long does it take after the start? On a failure: the toast text and
ux0:data/SaveSyncAD/app.log (lines starting with "dropbox:"). Also: does the app still start and scan as before
(it now asks for a bigger heap, 48 MB)?

## What to report

Per tab: wrong or missing games, wrong names, missing icons (with the app.log),
homebrew games that are not found, apps that should be hidden but are not.
Check the animations: do they run smoothly, or does the app stutter anywhere?
Ad-Hoc: does the connection come up from the menu, does sending from either console work,
does the incoming dialog appear, does a restored save load in the game, and does
Disconnect followed by Connect work again WITHOUT restarting the app (that last step
is not verified yet)? Send ux0:data/SaveSyncAD/app.log from both consoles.
