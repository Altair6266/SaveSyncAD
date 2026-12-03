# Save SyncAD

Fast save exchange between PS Vita consoles: **Ad-Hoc** (console to console,
no router) as the main transport, **Dropbox** as the second one. Games can be
marked for automatic sync at start-up.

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

## GitHub builds and website

Upload the extracted source folder's **contents**, including `.github/`, to the
repository root. **Actions > Build VPK > Run workflow** builds the app directly
with VitaSDK on Ubuntu, without Docker. Download the VPK from the run's artifacts.

For the Dropbox HTML, select **Settings > Pages > Source: GitHub Actions**, then
run **Actions > Publish Dropbox setup page**. Only the HTML is published.
Full setup and limitations: [GitHub instructions](docs/GITHUB.md).

## Optional: unpack Dropbox backups

Save SyncAD uploads ZIP backups. To browse their files on a PC, you can set up
Dropbox's **Unzip files** folder automation separately. Keep the original ZIPs
for restoration and sync; edits to extracted copies are not synced back to Vita.
See the [app instructions](app/README.md#optional-unzip-backups-in-dropbox).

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
