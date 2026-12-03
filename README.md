# Save SyncAD

Fast save exchange between PS Vita consoles: **Ad-Hoc** (console to console,
no router) as the main transport, **Dropbox** as the second one. Plus function to
mark games for automatic sync at start-up.

>[!NOTE]
Created with AI-assisted. Tested on pair of two physical PS Vita's.

## Instruction
1. Download and install `.vpk` file from release. For offline AD-Hoc transfer that's all.

## Optional (for DropBox)
2. Follow steps on the [configurator page](https://altair6266.github.io/SaveSyncAD/) to obtain the configuration file 
3. Place the configurator file in the following folder of the console SD card: ux0:/data/SaveSyncAD/dropbox.ini
>[!WARNING]
Keep dropbox.ini in private

| Features |
|---------|
| Save browser, dated ZIP backups and restore UI | 
| Homebrew utility filtering and game save paths | 
| Dropbox connection, HTTPS reuse, auto-sync and games upload |
| Dropbox download/restore and deletion |
| Ad-Hoc protocol and sessions | 

## Requirements

- PS Vita with a jailbreak (HENkaku), "Enable unsafe homebrew" ON: the app
  reads and writes `ux0:user/00/savedata`.
- Dropbox uses the bundled **libcurl + OpenSSL** transport and CA list. It does
  not use the console's system SSL; this transport does not require iTLS-Enso.
- Raw ("encrypted") mode works between consoles of the same PSN account.
  For games across accounts work is not guaranteed.

## Diagnose test folders

Hardware tests: `probe/` (Ad-Hoc diagnostics), `e2e/` (sessions); the app
itself is in `app/`.
