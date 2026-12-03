// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Save library: which games have a save on this console.
 *
 * Without the system database (no SQLite): the list comes from the save
 * folders themselves (ux0:user/00/savedata/<TITLEID>), names and icons from the
 * installed apps' sce_sys/param.sfo and icon0.png (ux0:app, gro0:app, ...).
 * A save whose app is not installed is still listed, named by its folder.
 * (Games whose save folder differs from their title id would need app.db;
 * not handled yet.)
 */
#ifndef SX_LIBRARY_H
#define SX_LIBRARY_H
#include <stddef.h>
#include <stdint.h>
#include "kvstore.h"
#include "proto.h"

typedef enum { SX_KIND_VITA = 0, SX_KIND_PSP = 1, SX_KIND_RETROARCH = 2, SX_KIND_HOMEBREW = 3 } sx_kind;

/* One game = one set of save "members" (files or folders) below a base folder
 * (see transfer.h, member sets). */
typedef struct {
    sx_kind kind;
    char title_id[SX_TITLE_LEN];     /* STABLE id used for marks, sync state and transfers:
                                        Vita: the save folder's name, e.g. PCSB00079
                                        PSP:  "PSP_" + 9-char title id, e.g. PSP_ULUS10041
                                        RetroArch: "RA_" + 8 hex digits of a hash of the ROM name */
    char name[96];                   /* game title, or title_id if unknown */
    char save_path[SX_PATH_MAX];
    char icon_path[SX_PATH_MAX];     /* the preferred icon file, "" if none */
    char icon_alt[3][SX_PATH_MAX];   /* further candidates: icons inside installed apps can be unreadable
                                        (protected files), so the UI tries them in turn */
    int n_icon_alt;
    int installed;                   /* an app folder with this id exists */
    int root_index;                  /* which save root it was found in (0 = first) */
    int icon_source;                 /* 0 none, 1 app folder, 2 system metadata folder, 3 the save itself (diagnostics) */
    uint64_t account_id;             /* Vita: ACCOUNT_ID of the save (sce_sys/param.sfo), 0 = unknown */
    char base[SX_PATH_MAX];          /* folder the members are relative to */
    char **members;                  /* relative paths; owned by the entry */
    size_t n_members;
} sx_game;

/* Where the system keeps what it knows about an app. `pattern` contains one "%s" (the title id).
 * Inside such a folder the scanner looks for sce_sys/param.sfo (or param.sfo) for the title and
 * sce_sys/icon0.png (or icon0.png) for the icon. `installed` marks real app folders; metadata
 * folders (e.g. "ur0:appmeta/%s") only supply a name and an icon. */
typedef struct { const char *pattern; int installed; } sx_info_dir;

/* Official PS Vita game ids: "PCS" + a letter A..I + 5 digits (PCSA00001 ... PCSI99999). */
int sx_is_official_id(const char *id);

/* Typical Vita setup:
 *   save roots "ux0:user/00/savedata", "grw0:savedata" (game cards);
 *   info dirs  "ux0:app/%s" "gro0:app/%s" "uma0:app/%s" "imc0:app/%s" "xmc0:app/%s" (installed = 1)
 *              "ur0:appmeta/%s" "ux0:appmeta/%s" (installed = 0).
 * If a title id appears in several save roots, the first root wins. With official_only, folders whose
 * name is not an official game id are skipped (homebrew apps are handled by the Homebrew tab).
 * Name: from the first info dir that has one; icon: the first that has one, else the save's own
 * sce_sys/icon0.png. Games with a known name come first, sorted by name, then the unnamed ones by id.
 * A root that cannot be opened is skipped; SX_ERR_FS only if none could be opened.
 * Free with sx_library_free(). Returns 0, or a negative SX_ERR_*. */
int sx_library_scan(const char *const *save_roots, size_t n_save, const sx_info_dir *info, size_t n_info,
                    int official_only, sx_game **out, size_t *count);
void sx_library_free(sx_game *g, size_t count);

/* PSP games under Adrenaline: ux0:pspemu/PSP/SAVEDATA/<ID9><SUFFIX> folders (4 letters + 5 digits
 * + suffix), grouped by the 9-character id; title from the slot's PARAM.SFO, icon ICON0.PNG.
 * SX_ERR_FS if the folder cannot be opened. */
int sx_library_scan_psp(const char *psp_save_root, sx_game **out, size_t *count);

/* RetroArch: <root>/savefiles and <root>/savestates (one extra folder level allowed, for
 * "sort saves by core"). A game = the files named after its ROM: battery saves
 * (srm sav rtc eep fla mcr dsv bsv) and savestates (.state, .stateN, .state.auto).
 * SX_ERR_FS if neither folder exists. */
int sx_library_scan_retroarch(const char *retroarch_root, sx_game **out, size_t *count);

/* How sx_commit_members() treats an entry: 0 for RetroArch and nested Homebrew
 * members (individual files), 1 for other entries (top-level folders/files). */
int sx_game_install_depth(const sx_game *g);
const char *sx_kind_name(sx_kind k);       /* "vita" "psp" "retroarch" "homebrew" */

/* Same as sx_dir_stats, for a whole entry (all its members). */
int sx_game_stats_limited(const sx_game *g, uint32_t max_files, uint64_t *bytes, uint32_t *files, int64_t *newest_mtime, int *complete);
int sx_game_stats(const sx_game *g, uint64_t *bytes, uint32_t *files, int64_t *newest_mtime);

/* Like sx_dir_stats / sx_game_stats, but stop after max_files files (0 = no limit): for big folders
 * (homebrew data folders can hold gigabytes). *complete = 0 if the limit was hit (the numbers are then
 * a lower bound). */
int sx_dir_stats_limited(const char *dir, uint32_t max_files, uint64_t *bytes, uint32_t *files, int64_t *newest_mtime, int *complete);

/* Size, file count and newest modification time of a folder. mtime is
 * informational only (not reliable on encrypted saves). */
int sx_dir_stats(const char *dir, uint64_t *bytes, uint32_t *files, int64_t *newest_mtime);


/* ---- Homebrew: games and ports have no standard save place, so each one is a PROFILE chosen by the
 * user: a base folder and the members (files/folders below it) that hold the saves. Stored in the
 * settings as hb.<ID>.name / .base / .n / .m0 .m1 ... ---- */
int sx_hb_profile_set(sx_kv *kv, const char *id, const char *name, const char *base, const char *const *members, size_t n);
int sx_hb_profile_remove(sx_kv *kv, const char *id);
/* The Homebrew tab: every profile, plus every installed non-official app that has a folder that
 * could hold saves (see sx_hb_candidates) unless it is hidden. No manual adding needed.
 * Entries whose save folder is missing are still listed. */
int sx_library_scan_homebrew(const sx_kv *kv, const sx_info_dir *info, size_t n_info,
                             const char *const *app_roots, size_t n_app, const char *save_root, const char *data_root,
                             sx_game **out, size_t *count);
typedef void (*sx_hb_log_fn)(const char *fmt, ...);
/* Same scan, with optional diagnostics about automatic exclusions. */
int sx_library_scan_homebrew_logged(const sx_kv *kv, const sx_info_dir *info, size_t n_info,
                             const char *const *app_roots, size_t n_app, const char *save_root, const char *data_root,
                             sx_game **out, size_t *count, sx_hb_log_fn log);

/* Hiding: not every homebrew app is a game (mGBA, Moonlight, file managers...). hide.<ID>=1 hides an app,
 * hide.<ID>=0 shows it even if it would be hidden by default (known non-game apps, by name). */
int sx_hb_is_hidden(const sx_kv *kv, const char *id, const char *name);
/* NULL when visible; otherwise a stable diagnostic string. User overrides win. */
const char *sx_hb_hide_reason(const sx_kv *kv, const char *id, const char *name);
int sx_hb_set_hidden(sx_kv *kv, const char *id, int hidden);

/* Installed non-official apps with a candidate under data_root, e.g.
 * ux0:data/<id> or ux0:data/<title>. save_root is retained for API compatibility
 * but is not searched. `app_roots` are plain folders such as "ux0:app". */
typedef struct {
    char id[SX_TITLE_LEN];
    char name[96];
    char icon_path[SX_PATH_MAX];
    char base[SX_PATH_MAX];       /* the supplied data root */
    char member[128];             /* the folder below `base` */
    int known_layout;             /* recognised port: never fall back to packing all assets */
    int selection;                /* 0 detect save entries, 1 whole directory, 2 exact file */
} sx_hb_candidate;
int sx_hb_candidates(const char *const *app_roots, size_t n_app, const char *save_root, const char *data_root,
                     sx_hb_candidate **out, size_t *count);

#endif

