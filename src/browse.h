#pragma once
typedef struct { char name[128]; char artist[128]; int *songs; int n; int rep; } Album;
typedef struct { char name[128]; int *albums; int nalb; int nsongs; } Artist;
extern Album  *g_albums;  extern int g_nalbums;
extern Artist *g_artists; extern int g_nartists;
extern int *g_sorted;   /* song indices sorted by current song sort mode */
void browse_build(void);
void browse_free(void);   /* call after lib_scan */

/* U6: Multi-dimensional sorting & in-memory folder browser */
typedef enum {
    SORT_NAME = 0,       /* Album name / Song title */
    SORT_ARTIST = 1,     /* Artist name */
    SORT_PATH_OR_N = 2,  /* Albums: track count desc; Songs: folder/path order */
    SORT_MODE_COUNT = 3
} BrowseSortMode;

void           browse_set_sort(BrowseSortMode mode);
BrowseSortMode browse_get_sort(void);
const char    *browse_sort_label(BrowseSortMode mode);
void           browse_apply_sort(void);

typedef struct {
    int  is_dir;         /* 1 = subdirectory, 0 = song */
    char name[160];      /* display name (folder basename or song title) */
    char rel_path[512];  /* relative path from music_root (for folders) */
    int  song_idx;       /* song index in g_songs (for songs), or rep song (for folders) */
    int  song_count;     /* total songs inside this folder (for folders) */
} FolderEntry;

/* Lists immediate children (folders first, then songs) under rel_dir ("" = music_root). */
int browse_list_dir(const char *music_root, const char *rel_dir, FolderEntry **out_entries);
/* Collects all song indices recursively inside rel_dir into malloc'd array. Returns count. */
int browse_collect_dir_songs(const char *music_root, const char *rel_dir, int **out_songs);
/* First-letter / bucket helper for quick jump (returns 'A'..'Z', '#', or '*' for CJK/non-ASCII). */
char browse_letter_bucket(const char *s);
int  browse_find_song_by_path(const char *path); /* O(log N) lookup by exact path, -1 if not found */
