# Host test of the Vita Ad-Hoc transport

`test_ptp_session.c` compiles the REAL `src/vita/adhoc_ptp.c` (send coalescing,
poll via PtpRecv + pushback, recv, flush) on a PC against a fake PTP that
behaves like the hardware as far as we know it (data in small segments; a
BLOCKING receive ignores its timeout and waits for data forever; non-blocking
receive returns WOULD_BLOCK; the stat call reports the receive-buffer size)
and runs the whole session test suite over it.

It is NOT part of `make test`: it needs the VitaSDK headers (psp2/...) on the
include path, plus stubs for the other SCE calls (included in the file).
Build (adjust -I to your SDK headers):

    gcc -std=gnu11 -g -fsanitize=address,undefined -DSX_VITA=1 -I<vitasdk headers> \
        ../../src/core/*.c test_ptp_session.c -o t -pthread
    SXA_MODE=0 ./t     # non-blocking receive as the "is there data?" probe
    SXA_MODE=1 ./t     # GetPtpStat as the probe

It found a real bug in the first version of the session code (the BYE frame
stayed in the send buffer), now fixed.
