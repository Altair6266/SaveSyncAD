# Session test on two consoles

Tests the whole chain on hardware: Ad-Hoc connection, the session layer
(push / pull / manifest in either direction, auto-accepted offers),
verification and commit with .bak. Touches only ux0:data/savexfer_e2e/.

## Build (run from the PROJECT ROOT, the folder that contains e2e/ and src/)

    docker run --rm -v "%cd%":/work -w /work/e2e vitasdk/vitasdk sh -c "mkdir -p build && cd build && cmake .. && make"

Result: e2e/build/savexfer_e2e.vpk. Install on BOTH consoles.

## Run

1. Start the app on both consoles. Optional: press Up (before connecting) to
   switch how the app checks for incoming data, "nonblock" (default) or
   "ptpstat". Use the SAME setting on both. If one mode hangs, restart the app
   and try the other. Then press Cross on both, pass the system dialog.
2. When the log says "SESSION OPEN", on either console:
   - Cross     push the generated test folder to the other console
   - Triangle  pull it from the other console
   - Square    exchange manifests (title, hash, size) and log the peer's
   - Circle    disconnect cleanly
3. Try: push from A, push from B, pull on both, push on BOTH at the same time
   (press Cross on both together), manifest, then Circle.
4. Start = exit. Send back ux0:data/savexfer_e2e/e2e.log from both consoles.

The point of the test is to confirm that waiting for incoming data on the
PTP socket (sceNetAdhocPollSocket) works as the session layer assumes.

## What to send back

- ux0:data/savexfer_e2e/e2e.log from BOTH consoles.
- The log now contains `nonblock recv #1..#6` / `ptp stat #1..#6` lines (what
  the Ad-Hoc stack returns for each way of checking for data) and `[diag] steps=... where=...` lines every 3 seconds.
  If a console seems stuck, these show where.
