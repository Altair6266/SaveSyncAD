# Hardware results (two real PS Vitas, probe build 5)

Verified on hardware (both consoles, adjacent):

- Dialog: `SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_CONN` on BOTH consoles works.
- `sceNetAdhocInit` needs `SCE_SYSMODULE_PSPNET_ADHOC` loaded first
  (without it the app crashes inside the call).
- The dialog needs, once at start: `sceAppUtilInit` +
  `sceCommonDialogSetConfigParam` (language, enter button).
- adhocctl id type `RESERVED`, 9-char id = the app title id, also copied to
  `npCommunicationId` in the dialog param; group pointer never NULL (all
  zero = unnamed). JOIN mode rejects timeout 0 (needs e.g. 60 s).
- `sceNetAdhocctlInit` may return ALREADY_INITIALIZED (0x80410b07): harmless.
- Peer list = array of `SceNetAdhocctlPeerInfo`, excludes self.
- PTP: Listen/Accept on one side, Open/Connect on the other works.
  640 KiB, 0 corrupted bytes. A single PtpSend of 65536 bytes is accepted.
- Throughput: ~210-290 KiB/s sustained (receiver side), chunk size barely
  matters. Sender-side numbers include PTP buffer fill and are optimistic.

- After exiting the test app (Start -> sceNetAdhocctlTerm/sceNetAdhocTerm),
  the Ad-Hoc mode switched off on its own and the console's normal Wi-Fi
  connection came back (user report, no manual reconnect).

Not yet verified: distance / interference, many sessions in a row,
native savedata access.

## Session test (e2e v2), first run

- Connection, hello and "SESSION OPEN" worked on both consoles, then no
  command was processed and nothing more was logged: the worker was stuck.
  The only new call was sceNetAdhocPollSocket (used by the first
  ptp_poll()). It was replaced by sceNetAdhocPtpRecv with a short timeout plus
  a pushback buffer (the call proven by the earlier tests). Diagnostics lines
  "[diag] steps=... where=..." were added to see where a stall happens.
  The host test against a fake PTP (tests/vita_host/) also found that the
  BYE frame stayed in the send buffer when a session ended; a flush hook
  was added to the transport interface.

## Session test (e2e v2), second run

- Log: `steps=0 where=poll polls=1` unchanged for over a minute: the worker
  never returned from a blocking sceNetAdhocPtpRecv with a 1 ms timeout.
  CONCLUSION: a blocking PtpRecv on the Vita does not honour its timeout
  (it waits for data). The earlier tests never showed it because data always
  arrived. Nothing may rely on blocking-call timeouts.
- The transport now asks "is there data?" without blocking, in one of two ways
  switchable in the e2e menu (Up, same on both consoles):
    nonblock: PtpRecv with SCE_NET_ADHOC_F_NONBLOCK (WOULD_BLOCK when empty)
    ptpstat : sceNetAdhocGetPtpStat, the socket's receive-buffer byte count
  A blocking PtpRecv is only issued when data is known to be there.
  Both modes are UNVERIFIED on hardware; the log records what each returns.

## Session test (e2e v2), third run: SUCCESS

Both ways of waiting for data work on two real consoles (firmware 3.60):
- nonblock: PtpRecv with SCE_NET_ADHOC_F_NONBLOCK returns 0x80410709
  (WOULD_BLOCK) in about 5 us when empty, otherwise the data (all transfers,
  including the data path, went through it).
- ptpstat: sceNetAdhocGetPtpStat reports state=4 (established) and the
  receive/send buffer byte counts; blocking reads were issued only when
  data was known to be there.
Verified in both modes, in both directions: push (Cross), pull (Triangle),
manifest exchange (Square), clean disconnect (Circle). Received folders were
committed to received/ with the old copy kept as .bak. The content hash
of the test folder (sx_tree_hash) was identical on both consoles.
Default: nonblock; ptpstat stays as a fallback.
Not verified yet: simultaneous push from both consoles (collision) on
hardware; throughput of the session transfers (not logged); distance.
