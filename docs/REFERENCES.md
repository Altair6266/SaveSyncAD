# What we learned from the reference projects

Read only for ideas and facts; all are GPL, so nothing is copied unless a file is
marked GPL-3.0 (the project is GPL-3.0-or-later; copying GPL-3.0-only code would
make that file GPL-3.0).

## vita-savemgr / Save Manager++ (GPLv3)
- Decrypted backup = copy of the save folder through a PFS mount, without
  sce_pfs/, sce_sys/safemem.dat, sce_sys/keystone, sce_sys/sealedkey.
- Decrypted restore needs an existing save folder on the target; afterwards it
  rewrites ACCOUNT_ID in sce_sys/param.sfo with the console's account id
  (registry /CONFIG/NP account_id).
- Modules kernel.skprx / user.suprx are taken from ux0:VitaShell/module/.
  VitaShell's kernel module knows firmware 3.55 - 3.73 only.

## Save Keeper (GPLv3)
- Backs up save folders as ZIP, restores by unpacking over the folder; no
  decryption, same-account assumption. Google Drive sign-in by QR code.

## save-sync (GPL-3.0), Rust app + server
- Game list from ur0:/shell/db/app.db (SQLite; needs VitaShell's "psp2_rw" VFS
  because the stock VFS cannot open it): title id, REAL id (= save folder name),
  title, icon. Only ids starting with "PCS".
  Query keys: tbl_appinfo key 566916785 (title ids), key 278217076 (real id).
- Fallback when the database is unusable: scan save folders named PCS*.
- Save roots: ux0:user/00/savedata AND grw0:savedata (game cards).
- Sync statuses InSync / UploadNeeded / DownloadAvailable / Conflict /
  LocalOnly / CloudOnly from three hashes (local, cloud, last synced): the
  same model as core/syncstate.c.
- Also handles PSP saves (ux0:pspemu/PSP/SAVEDATA, folders <TITLEID><SUFFIX>)
  and RetroArch saves: possible later categories ("PSP", "Homebrew" tabs).
- HTTPS on the Vita needs the iTLS-Enso plugin (documented requirement).

## LocalSend (idea only)
- Open protocol: REST API over HTTPS with a per-device self-generated
  certificate, port 53317, discovery on the local network. A LocalSend-
  compatible "Wi-Fi mode" would let the Vita exchange saves with phones and PCs.
  Open question: can the Vita run an HTTPS server? Not investigated.

## Our status against this
- Done: save roots incl. game cards, names/icons from installed apps' param.sfo
  and icon0.png (works when the save folder is named like the title id).
- Done: PSP (Adrenaline) games grouped by the 9-character id, RetroArch games as
  sets of files named after the ROM; "member sets" (a game = files or folders below a
  base folder) in the transfer layer, hashing and a safe install with backup and rollback.
- Note: save-sync treats ".state.auto" as part of the extension; we parse
  <rom>.state, <rom>.stateN and <rom>.state.auto explicitly.
- Not done: app.db mapping for games whose save folder differs from the title id.
- Not verified: whether PSP saves can be moved between Adrenaline installs as plain
  files (they may be bound to console keys); RetroArch saves are plain files.
