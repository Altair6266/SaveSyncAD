# Save SyncAD

Fast save exchange between PS Vita consoles: **Ad-Hoc** (console to console,
no router) as the main transport, **Dropbox** as the second one. Plus function to
mark games for automatic sync at start-up.

## Instruction
1. Download and install `.vpk` file from release. For offline AD-Hoc transfer that's all.

## Optional (for DropBox)
2. Follow steps on the [configurator page](https://aEtair6266.github.io/SaveSyncAD/) to obtain the configuration file 
3. Place the configurator file in the following folder of the console SD card: ux:/data/SaveSyncAD/dropbox.ini
*Keep dropbox.ini in private, that's your login token.

Source update **0.65** includes data-only Homebrew save profiles, an offline
category catalog, a default DSVita exception, colored button hints and Dropbox
sync over persistent HTTPS connections. See the [profile table](docs/HOMEBREW-SAVES.md)
and [release notes](docs/CHANGES-0.65.md).

| Feature | Validation |
|---------|------------|
| Save browser, dated ZIP backups and restore UI | Works on Vita (user report); portable backup/restore core tested on PC |
| Homebrew utility filtering and game save paths | Confirmed in the user's Vita log; completeness varies by port |
| Dropbox connection, HTTPS reuse, auto-sync and Stardew Valley upload | Successful operations recorded in the Vita log from 2026-12-03 |
| Dropbox download/restore and deletion | Probe and PC coverage; the latest app log does not establish a complete restore test |
| Hollow Knight root DAT profiles and backups | Regression and archive/restore checks passed on PC; this fix still needs a new Vita build |
| Ad-Hoc protocol and sessions | Earlier probe/e2e tests on two consoles; the complete current app flow still needs verification |
| Dropbox sign-in HTML: EN / RU / UA / JP | Offline PKCE, localization and error-path checks passed |
| GitHub Actions VPK build and Pages deployment | Configuration included; first repository run pending |

Cross-account decryption is not implemented. Historical investigations and older
milestones remain in `docs/`; the table above describes the current evidence.

## Requirements

- PS Vita with a jailbreak (HENkaku), "Enable unsafe homebrew" ON: the app
  reads and writes `ux0:user/00/savedata`.
- Dropbox uses the bundled **libcurl + OpenSSL** transport and CA list. It does
  not use the console's system SSL; this transport does not require iTLS-Enso.
- Raw ("encrypted") mode works between consoles of the same PSN account, and
  for some games across accounts; it is not guaranteed.

## Build and test on a PC

    make test        # core library: protocol, sessions, sync logic (ASan/UBSan)

Hardware tests: `probe/` (Ad-Hoc diagnostics), `e2e/` (sessions); the app
itself is in `app/`; each has its own README. See docs/REFERENCES.md for what we
learned from similar projects. License: GPL-3.0-or-later.
