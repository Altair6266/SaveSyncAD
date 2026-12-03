// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * ZIP archives for backups. Standard ZIP (stored or deflate via zlib), so a
 * backup can be opened on a PC too. The reader treats the archive as hostile:
 * every offset and size is bounds-checked, names must be safe relative paths
 * (no "..", no absolute paths, no ':'), sizes claimed in the headers are
 * enforced while inflating (zip bombs), CRC-32 of every file is verified.
 */
#ifndef SX_ZIP_H
#define SX_ZIP_H
#include <stddef.h>
#include <stdint.h>

typedef struct { int year, month, day, hour, min, sec; } sx_datetime;

typedef struct sx_zip_writer sx_zip_writer;

/* Create `path` (overwritten). `when` is stored as the modification time of every entry. */
sx_zip_writer *sx_zip_create(const char *path, const sx_datetime *when);
int sx_zip_add_file(sx_zip_writer *w, const char *name_in_zip, const char *src_path);
int sx_zip_add_buffer(sx_zip_writer *w, const char *name_in_zip, const void *data, size_t n);
/* Write the directory and close. Frees `w`. Returns 0, or an error (the file may then be incomplete: delete it). */
int sx_zip_close(sx_zip_writer *w);
/* Close and delete the partial file. Frees `w`. */
void sx_zip_abort(sx_zip_writer *w);

typedef void (*sx_zip_progress)(uint64_t done, uint64_t total, void *user);

/* Unpack into `dest` (created). Refuses archives whose files add up to more than
 * max_total bytes. On failure the partly written `dest` is removed. */
int sx_zip_extract(const char *zip_path, const char *dest, uint64_t max_total, sx_zip_progress cb, void *user);

/* Read one small entry (e.g. the metadata file) into buf. SX_ERR_NOTFOUND if absent. */
int sx_zip_read_entry(const char *zip_path, const char *name, void *buf, size_t cap, size_t *len);

/* Number of files and their total uncompressed size, not counting the entry `skip_name` (may be NULL). */
int sx_zip_info(const char *zip_path, const char *skip_name, uint32_t *files, uint64_t *bytes);

#endif
