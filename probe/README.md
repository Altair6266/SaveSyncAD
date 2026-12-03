# SaveXfer hardware probe

Measures what the Vita Ad-Hoc stack really does, before the transfer app is
built on it. Uses only calls declared in the VitaSDK headers.

## Build (Docker, from this folder)

Check that vita2d is in the image:

    docker run --rm vitasdk/vitasdk sh -c "ls /usr/local/vitasdk/arm-vita-eabi/include | grep -i vita2d"

Build (Windows cmd, current dir = probe/):

    docker run --rm -v "%cd%":/work -w /work vitasdk/vitasdk sh -c "mkdir -p build && cd build && cmake .. && make"

Result: build/savexfer_probe.vpk. Install it with VitaShell on BOTH consoles.

## Run

1. Start the app on both consoles.
2. Console A: Cross (dialog "create"). Console B: Circle (dialog "join").
   Finish the system dialog on both.
3. Wait: peers are found, the console with the lower MAC listens, the other
   sends 5 x 128 KiB with chunk sizes 512 ... 65536 and prints speed.
4. Start = exit.

Variants if something fails (try in this order, log each attempt):
- Square: PSP_ADHOC_CONN dialog instead of create/join.
- Hold L while pressing the button: adhocctl is initialised AFTER the dialog.

## What to send back

ux0:data/savexfer_probe/probe.log from both consoles.
