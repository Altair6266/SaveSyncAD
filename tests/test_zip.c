// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "../src/core/proto.h"
#include "../src/core/transfer.h"
#include "../src/core/zip.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("  FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
static const char *T = "/tmp/sx_zip_test";

static int sh(const char *fmt, ...)
{
    char cmd[1500];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    return system(cmd);
}
#define SH_OK(...) do { if (sh(__VA_ARGS__)) { printf("  FAIL line %d: command failed\n", __LINE__); failures++; } } while (0)

static int exists(const char *p) { struct stat st; return lstat(p, &st) == 0; }

static void make_sources(const char *dir)
{
    SH_OK("rm -rf %s && mkdir -p %s/sub/deeper", dir, dir);
    SH_OK("cd %s && : > empty.bin && printf 'hello world' > small.txt"
          " && python3 -c \"import sys; sys.stdout.buffer.write((b'SAVEDATA-0123456789' * 20000))\" > compressible.bin"
          " && head -c 200000 /dev/urandom > random.bin && printf 'nested' > sub/deeper/n.txt"
          " && printf 'utf8' > 'sub/сохранение.dat'", dir);
}

static size_t file_size(const char *p) { struct stat st; return stat(p, &st) == 0 ? (size_t)st.st_size : 0; }

static void test_roundtrip(void)
{
    printf("roundtrip + interoperability with python/unzip\n");
    char src[200], zip[200], out[200], p[300];
    snprintf(src, sizeof src, "%s/src", T); snprintf(zip, sizeof zip, "%s/a.zip", T); snprintf(out, sizeof out, "%s/out", T);
    make_sources(src);
    sx_datetime when = { 2026, 7, 11, 2, 52, 41 };
    sx_zip_writer *w = sx_zip_create(zip, &when);
    CHECK(w != NULL);
    const char *names[] = { "empty.bin", "small.txt", "compressible.bin", "random.bin", "sub/deeper/n.txt", "sub/сохранение.dat" };
    for (size_t i = 0; i < 6; i++) {
        snprintf(p, sizeof p, "%s/%s", src, names[i]);
        CHECK(sx_zip_add_file(w, names[i], p) == SX_OK);
    }
    const char *meta = "ssad=1\nid=PCSB00079\n";
    CHECK(sx_zip_add_buffer(w, "SSAD.META", meta, strlen(meta)) == SX_OK);
    CHECK(sx_zip_add_file(w, "../evil", p) == SX_ERR_PATH);                 /* the writer refuses unsafe names ... */
    CHECK(sx_zip_close(w) == SX_ERR_PATH);                                  /* ... and the failure is sticky */
    CHECK(!exists(zip));                                                     /* an incomplete archive is not left behind */

    w = sx_zip_create(zip, &when);
    for (size_t i = 0; i < 6; i++) { snprintf(p, sizeof p, "%s/%s", src, names[i]); CHECK(sx_zip_add_file(w, names[i], p) == SX_OK); }
    CHECK(sx_zip_add_buffer(w, "SSAD.META", meta, strlen(meta)) == SX_OK);
    CHECK(sx_zip_close(w) == SX_OK);
    CHECK(file_size(zip) < 200000 + 1000 + 40000);                           /* compressible.bin (380 KB) shrank */

    SH_OK("python3 -c \"import zipfile,sys; z=zipfile.ZipFile(sys.argv[1]); assert z.testzip() is None; "
          "m={i.filename:i.compress_type for i in z.infolist()}; "
          "assert m['compressible.bin']==8 and m['random.bin']==0 and m['empty.bin']==0 and m['small.txt']==0, m; "
          "assert z.read('SSAD.META')==b'ssad=1\\nid=PCSB00079\\n'\" %s", zip);
    SH_OK("unzip -tq %s > /dev/null", zip);                                  /* an independent implementation agrees */

    CHECK(sx_zip_extract(zip, out, 1u << 30, NULL, NULL) == SX_OK);
    SH_OK("rm %s/SSAD.META && diff -r %s %s", out, src, out);

    char buf[64]; size_t n = 0;
    CHECK(sx_zip_read_entry(zip, "SSAD.META", buf, sizeof buf, &n) == SX_OK && n == strlen(meta) && !memcmp(buf, meta, n));
    CHECK(sx_zip_read_entry(zip, "nope", buf, sizeof buf, &n) == SX_ERR_NOTFOUND);
    CHECK(sx_zip_read_entry(zip, "compressible.bin", buf, sizeof buf, &n) == SX_ERR_LIMIT);   /* bigger than the buffer */
    uint32_t files = 0; uint64_t bytes = 0;
    CHECK(sx_zip_info(zip, "SSAD.META", &files, &bytes) == SX_OK && files == 6 && bytes == 0 + 11 + 380000 + 200000 + 6 + 4);

    /* a zip made by another tool: deflate, directory entries, a different order */
    char pz[200]; snprintf(pz, sizeof pz, "%s/py.zip", T);
    SH_OK("cd %s && python3 -c \"import zipfile,sys; z=zipfile.ZipFile(sys.argv[1],'w',zipfile.ZIP_DEFLATED); "
          "z.write('sub/deeper/n.txt'); z.write('compressible.bin'); z.writestr('d/', ''); z.writestr('d/x.txt','py'); z.close()\" %s", src, pz);
    char out2[200]; snprintf(out2, sizeof out2, "%s/out2", T);
    CHECK(sx_zip_extract(pz, out2, 1u << 30, NULL, NULL) == SX_OK);
    snprintf(p, sizeof p, "%s/d/x.txt", out2); CHECK(exists(p));
    snprintf(p, sizeof p, "%s/sub/deeper/n.txt", out2); CHECK(exists(p));
}

static void test_hostile(void)
{
    printf("hostile archives\n");
    char zip[200], out[200], evil[200];
    snprintf(zip, sizeof zip, "%s/h.zip", T); snprintf(out, sizeof out, "%s/hout/inner", T); snprintf(evil, sizeof evil, "%s/hout/evil", T);
    const char *bad_names[] = { "../evil", "a/../../evil", "/abs/evil", "C:/evil", "a\\\\b", "ux0:/evil", "./x", "a//b" };
    for (size_t i = 0; i < sizeof bad_names / sizeof bad_names[0]; i++) {
        SH_OK("rm -rf %s/hout && mkdir -p %s/hout", T, T);
        SH_OK("python3 -c \"import zipfile,sys; z=zipfile.ZipFile(sys.argv[1],'w'); z.writestr('ok.txt','fine'); z.writestr(sys.argv[2],'bad'); z.close()\" %s '%s'",
              zip, bad_names[i]);
        int rc = sx_zip_extract(zip, out, 1u << 30, NULL, NULL);
        CHECK(rc == SX_ERR_PATH);
        CHECK(!exists(evil) && !exists(out));            /* nothing was written, not even the harmless first file */
    }

    printf("size limits and zip bombs\n");
    SH_OK("rm -rf %s/hout && mkdir -p %s/hout", T, T);
    SH_OK("python3 -c \"import zipfile,sys; z=zipfile.ZipFile(sys.argv[1],'w',zipfile.ZIP_DEFLATED); z.writestr('zeros.bin', bytes(5*1024*1024)); z.close()\" %s", zip);
    CHECK(file_size(zip) < 20000);                                              /* 5 MB of zeros in a tiny file */
    CHECK(sx_zip_extract(zip, out, 1u << 20, NULL, NULL) == SX_ERR_LIMIT);      /* the claimed size is over the limit */
    CHECK(!exists(out));
    /* a lying header: claim 1000 bytes (in the local and the central header) while the stream holds 5 MB */
    SH_OK("python3 - %s <<'PY'\n"
          "import struct,sys\n"
          "d=bytearray(open(sys.argv[1],'rb').read())\n"
          "d[22:26]=struct.pack('<I',1000)\n"
          "c=d.rfind(b'PK\\x01\\x02'); d[c+24:c+28]=struct.pack('<I',1000)\n"
          "open(sys.argv[1],'wb').write(d)\nPY", zip);
    CHECK(sx_zip_extract(zip, out, 1u << 30, NULL, NULL) == SX_ERR_ARCHIVE);    /* caught while inflating */
    CHECK(!exists(out));
}

static void flip(const char *path, long off)
{
    FILE *f = fopen(path, "r+b");
    fseek(f, off, SEEK_SET);
    int c = fgetc(f);
    fseek(f, off, SEEK_SET);
    fputc(c ^ 0x55, f);
    fclose(f);
}

static void test_damage(void)
{
    printf("damaged archives\n");
    char src[200], zip[200], bad[200], out[200];
    snprintf(src, sizeof src, "%s/src", T); snprintf(zip, sizeof zip, "%s/g.zip", T);
    snprintf(bad, sizeof bad, "%s/bad.zip", T); snprintf(out, sizeof out, "%s/dout", T);
    sx_datetime when = { 2026, 1, 2, 3, 4, 5 };
    sx_zip_writer *w = sx_zip_create(zip, &when);
    char p[300];
    snprintf(p, sizeof p, "%s/small.txt", src); sx_zip_add_file(w, "small.txt", p);
    snprintf(p, sizeof p, "%s/random.bin", src); sx_zip_add_file(w, "random.bin", p);
    snprintf(p, sizeof p, "%s/compressible.bin", src); sx_zip_add_file(w, "compressible.bin", p);
    CHECK(sx_zip_close(w) == SX_OK);
    size_t size = file_size(zip);

    SH_OK("cp %s %s && true", zip, bad);
    flip(bad, 40);                                                   /* inside the stored data of small.txt */
    CHECK(sx_zip_extract(bad, out, 1u << 30, NULL, NULL) == SX_ERR_ARCHIVE && !exists(out));   /* CRC catches it */
    SH_OK("cp %s %s", zip, bad);
    flip(bad, 5000);                                                 /* inside random.bin */
    CHECK(sx_zip_extract(bad, out, 1u << 30, NULL, NULL) == SX_ERR_ARCHIVE && !exists(out));
    /* the central directory: damage the signature / the CRC / the offset of the LAST entry */
    FILE *zf = fopen(zip, "rb");
    uint8_t *all = malloc(size);
    CHECK(zf && fread(all, 1, size, zf) == size);
    fclose(zf);
    long last = -1;
    for (long i = (long)size - 4; i >= 0; i--)
        if (all[i] == 'P' && all[i + 1] == 'K' && all[i + 2] == 1 && all[i + 3] == 2) { last = i; break; }
    free(all);
    CHECK(last > 0);
    long fields[] = { 0, 16, 42 };                                   /* signature, crc32, local header offset */
    for (size_t k = 0; k < 3; k++) {
        SH_OK("cp %s %s", zip, bad);
        flip(bad, last + fields[k]);
        CHECK(sx_zip_extract(bad, out, 1u << 30, NULL, NULL) != SX_OK);
        CHECK(!exists(out));
    }
    SH_OK("cp %s %s", zip, bad);
    flip(bad, last + 12);                                            /* the modification time: harmless, accepted */
    CHECK(sx_zip_extract(bad, out, 1u << 30, NULL, NULL) == SX_OK);
    sx_remove_tree(out);

    SH_OK("head -c %zu %s > %s", size - 10, zip, bad);               /* truncated: no end record */
    CHECK(sx_zip_extract(bad, out, 1u << 30, NULL, NULL) == SX_ERR_ARCHIVE);
    SH_OK(": > %s", bad);
    CHECK(sx_zip_extract(bad, out, 1u << 30, NULL, NULL) == SX_ERR_ARCHIVE);
    SH_OK("head -c 5000 /dev/urandom > %s", bad);
    CHECK(sx_zip_extract(bad, out, 1u << 30, NULL, NULL) == SX_ERR_ARCHIVE);
    CHECK(sx_zip_extract("/tmp/sx_zip_test/does_not_exist.zip", out, 1u << 30, NULL, NULL) == SX_ERR_FS);

    printf("encrypted entries are refused\n");
    SH_OK("cp %s %s && python3 - %s <<'PY'\n"
          "import sys\nd=bytearray(open(sys.argv[1],'rb').read())\nc=d.rfind(b'PK\\x01\\x02'); d[c+8]|=1\nopen(sys.argv[1],'wb').write(d)\nPY", zip, bad, bad);
    CHECK(sx_zip_extract(bad, out, 1u << 30, NULL, NULL) == SX_ERR_ARCHIVE);

    printf("random corruption never crashes (200 rounds)\n");
    srand(12345);
    int ok = 0, refused = 0;
    for (int i = 0; i < 200; i++) {
        SH_OK("cp %s %s", zip, bad);
        int flips = 1 + rand() % 4;
        for (int k = 0; k < flips; k++) flip(bad, rand() % (long)size);
        int rc = sx_zip_extract(bad, out, 1u << 30, NULL, NULL);
        if (rc == SX_OK) { ok++; sx_remove_tree(out); } else refused++;
        char buf[64]; size_t n;
        sx_zip_read_entry(bad, "small.txt", buf, sizeof buf, &n);
        sx_zip_info(bad, NULL, NULL, NULL);
    }
    printf("  (%d accepted, %d refused)\n", ok, refused);
    for (int cut = 0; cut < (int)size; cut += 97) {                  /* truncated at many points */
        SH_OK("head -c %d %s > %s", cut, zip, bad);
        sx_zip_extract(bad, out, 1u << 30, NULL, NULL);
        sx_remove_tree(out);
    }
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    SH_OK("rm -rf %s && mkdir -p %s", T, T);
    test_roundtrip();
    test_hostile();
    test_damage();
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures != 0;
}
