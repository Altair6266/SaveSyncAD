# Backups

Each save can have any number of archives:

    ux0:data/SaveSyncAD/backups/<ID>/YYYYMMDD-HHMMSS.zip        manual
    ux0:data/SaveSyncAD/backups/<ID>/YYYYMMDD-HHMMSS-auto.zip   made before a restore

Standard ZIP (deflate or stored, readable on a PC). Inside:

- the save's files, with paths relative to the save's base folder (so the receiving
  console puts everything back in the same place: PCSB00079/..., ULUS10041DATA00/...,
  savefiles/Mario.srm, ...);
- SSAD.META, plain text: kind, id, name, created, device, depth, hash, files,
  bytes, base. `hash` is the content hash of the files (core/transfer.h,
  sx_tree_hash_members), the same value sync uses to decide what changed.

## Restore (sx_backup_restore)

1. A backup of the CURRENT save is made first ("-auto"), unless an identical one
   already exists. If it fails, the restore is cancelled.
2. The archive is unpacked to a temporary folder (names are checked: no "..",
   no absolute paths; sizes claimed in the headers are enforced; every file's
   CRC-32 is checked) and its content hash is compared with the one in SSAD.META.
3. The files are installed member by member; anything that already exists is
   moved away first. If an install step fails, everything installed so far is
   rolled back and the verified files stay in the temporary folder.

## Transfers (next stage)

The same archives are what gets sent: the sender sends the .zip, the receiver
keeps it in its own backups folder and then restores it. Sync compares the
content hash from SSAD.META.
