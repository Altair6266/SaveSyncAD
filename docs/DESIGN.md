# vita-savexfer: design notes

Goal: send save data between two PS Vita consoles over **Wi-Fi (TCP)** or
**Ad-Hoc**, selectable in the UI.

## Layers

    UI (vita2d)  ->  session (send / receive flow)
                          |
                  transfer.c  (manifest, per-file SHA-256, staging, commit)
                          |
                  proto.c     (framed messages, CRC32, path validation)
                          |
                  transport.h (reliable byte stream)
                     |                 |
              transport_fd.c      transport_adhoc.c   (stage 2/3)
              (TCP / sockets)     (PTP over sceNetAdhoc*)

The two transports only have to provide `send-all` / `recv-all`. Everything
above is identical, so the medium is a pure UI choice.

## Safety properties (covered by tests/test_transfer.c)

- Every frame has a CRC32; every file has a SHA-256 checked before success.
- Data lands in a staging dir first; nothing touches the real save until
  verification passes. Failure / cancel / decline removes the staging dir.
- Paths from the peer are validated (no `..`, absolute paths, `:`, `\`).
- Limits on file count, total size, nesting depth.
- Commit keeps the previous save as `<dest>.bak`.

## Stages

1. [done] Portable core + tests (this repo state).
2. Vita app skeleton: VitaSDK CMake, vita2d UI (mode: Send / Receive,
   transport: Wi-Fi / Ad-Hoc, game list, progress, cancel), Wi-Fi transport.
   Plain-file saves (emulators etc.) work end to end here.
3. Ad-Hoc transport (PTP) [src/vita/adhoc_ptp.c, verified with probe/;
   end-to-end test in e2e/] + native Vita saves:
   decrypted dump/restore through the system (savemgr approach).
   See docs/HARDWARE-RESULTS.md for what is confirmed on real consoles.

## Open questions to verify on real hardware

- Which `sceNetAdhoc*` calls are exposed by the current VitaSDK headers, and
  whether PTP (stream) or PDP (datagram) is usable from homebrew. If only PDP
  works, `transport_adhoc.c` must add its own sequencing/retransmit layer
  below `transport.h`.
- Whether POSIX `send/recv` works on sceNet sockets in VitaSDK newlib, or
  `transport_fd.c` needs a thin `sceNetSend/sceNetRecv` shim.
- Licensing: decide before copying any code from VitAdhoc (GPL-2.0) or
  vita-savemgr (GPLv3).

## License

GPL-3.0-or-later (see LICENSE; each source file carries an SPDX header).
Do not copy code from GPL-2.0-only projects into this tree; use them as
reference and write the code independently, or keep the copied part clearly
separated. Check each upstream file header for "only" vs "or later".
