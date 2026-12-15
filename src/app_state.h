#ifndef SONATA_APP_STATE_H
#define SONATA_APP_STATE_H

#include <SDL.h>
#include <SDL_ttf.h>
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>
#include "library.h"
#include "engine.h"
#include "browse.h"
#include "dl.h"
#include "platform.h"
#include "usbaudio_link.h"
#include "lyrics.h"
#include "i18n.h"
#include "sysfs_util.h"

/* ============================ IPC & App Constants ============================ */
#define CTL_PATH      "/tmp/vibe.ctl"
#define PID_PATH      "/tmp/vibe.pid"
#define UI_PATH       "/tmp/vibe.ui"
#define DEFAULT_MUSIC "/mnt/SDCARD/Music"
#define FAV_PL_NAME   "Favorites"
#define TINT_ALPHA    204
#define USB_OPT_COUNT 9
#define NTABS         6
#define THUMB_CAP     150
#define NFB           10

#define S(x) ((int)((x) * sc + 0.5f))

static const SDL_Color WHITE  = { 255, 255, 255, 255 };
static const SDL_Color GRAY   = { 170, 170, 182, 255 };
static const SDL_Color DIM    = { 120, 120, 132, 255 };
static const SDL_Color ACCENT = { 100, 210, 150, 255 };

/* ============================ Shared Enums ============================ */
enum { F_S, F_M, F_L, F_XL, F_NOTE, NF };
enum { BT_UP, BT_DOWN, BT_LEFT, BT_RIGHT, BT_A, BT_B, BT_X, BT_Y, BT_L1, BT_R1, BT_SELECT, BT_START, BT_MENU, BT_L2, BT_R2, BT_COUNT };
enum { HK_PAUSE, HK_NEXT, HK_PREV, HK_N };
enum { SCR_GRID, SCR_NOW, SCR_SEARCH, SCR_EQ, SCR_TAGS, SCR_PLNAME, SCR_USB_AUDIO, SCR_USB_DAC_DETAIL, SCR_HW, SCR_COUNT };
enum {
    M_RESUME, M_RESUME_LAST, M_BG, M_QUIT, M_USB_MTP, M_THEME, M_RESCAN, M_SEARCH,
    M_EQ, M_TAGS, M_ADDPL, M_LANG,
    M_QUEUE, M_SLEEP, M_FAV, M_RG, M_LYRICS, M_LRC_OFFSET, M_SORT,
    M_KEEP_AWAKE, M_ECO, M_CPU, M_CPU_UV, M_LED, M_DIM, M_USB_AUDIO, M_OS_ENGINE,
    M_SUB_AUDIO, M_SUB_HW, M_CONTROLS
};
enum { SLEEP_OFF = 0, SLEEP_15M, SLEEP_30M, SLEEP_45M, SLEEP_60M, SLEEP_TRACK, SLEEP_ALBUM, SLEEP_COUNT };
enum { VK_ALBUMS, VK_ARTISTS, VK_SONGS, VK_FOLDERS, VK_ARTIST_ALBUMS, VK_ALBUM_SONGS, VK_DOWNLOAD, VK_PLAYLISTS, VK_PL_SONGS };
enum { KR_NONE, KR_CHANGED, KR_SUBMIT, KR_CANCEL, KR_RIGHT };
enum { DS_HOME, DS_KEYS, DS_SEARCH, DS_QUEUE };

typedef enum {
    MODAL_NONE = 0,
    MODAL_MENU,
    MODAL_SUB_AUDIO,
    MODAL_SUB_HW,
    MODAL_THEME,
    MODAL_PICK_PL,
    MODAL_QUEUE,
    MODAL_CONTROLS,
    MODAL_POWEROFF
} ModalKind;

/* ============================ Shared Structs ============================ */
typedef struct { unsigned mask; int hold, armed, fired; Uint32 t0; } Hotkey;
typedef struct { char name[40]; uint32_t color, bg, bar, color2; int has_bg, has_bar, has_c2; } Theme;
typedef struct { char name[64]; char **p; int n, cap; } Playlist;
typedef struct { int kind, param, sel, top; float fy, oy; int has_o; int csel, psel; float camt, pamt; } View;
typedef struct { char text[200]; int layer, x, y, cur; } Kbd;

typedef struct {
    void (*draw)(void);
    void (*on_press)(int bt);
} ScreenOps;

/* ============================ Shared Global State (defined in main.c / owners) ============================ */
/* Graphics core (owned by ui_gfx.c) */
extern TTF_Font     *fonts[NF];
extern SDL_Window   *win;
extern SDL_Renderer *ren;
extern int           W, H;
extern float         sc;
extern float         gcol[3];
extern int           gtarget[3];
extern Uint32        g_marquee_next_ms;
extern Theme         themes[64];
extern int           nthemes, theme_cur;

/* Art loader state (owned by art_loader.c) */
extern SDL_Texture **th_tex;
extern uint8_t      *th_state;
extern uint32_t     *th_used;
extern uint32_t     *th_col;
extern int           th_n;
extern uint32_t      frame_no;
extern SDL_Texture  *now_tex;
extern SDL_Texture  *blur_tex;
extern uint32_t      now_col;

/* Input & config (owned by config.c / input_ctl.c) */
extern int    bl_default;
extern int    jmap[BT_COUNT];
extern int    jsmap[BT_COUNT];
extern Hotkey hks[HK_N];
extern int    audio_log;
extern int    start_dim;
extern int    toast_on;
extern int    clock_12h;
extern int    vis_ms;
extern int    axis_l2, axis_r2;

/* Core app state (owned by main.c) */
extern int           scr, dirty, pending_song, anim;
extern int           bg, want_quit, dbg;
extern int           g_keep_awake_cfg;
extern int           menu_open, menu_col, menu_sel;
extern int           menu_l_ids[14], menu_l_n, menu_r_ids[14], menu_r_n;
extern int           menu_target_song;
extern int           sub_open, sub_sel, sub_ids[12], sub_n;
extern int           controls_open, controls_scroll;
extern int           theme_open, theme_sel, theme_top, theme_orig;
extern int           pick_open, pick_sel, pick_top;
extern int           queue_open, queue_sel, queue_top;
extern int          *g_qbuf, g_qbuf_n, g_qbuf_cur;
extern int           g_poweroff_modal, g_poweroff_sel;
extern int           eq_ret_scr;
extern Uint32        g_now_active_ms, g_clean_last_ms;
extern float         g_clean_t;
extern int           g_clean_animating;
extern Uint32        g_dim_last_a_ms;
extern char          g_dim_eq_saved_id[32];
extern UsbLinkConfig g_usb_cfg;
extern OsOutMode     g_os_out_mode;
extern OsFilter      g_os_filter;
extern OsMult        g_os_mult;
extern OsDsdMode     g_os_dsd_mode;
extern int           g_os_headroom;
extern int           g_bt_gain_mode;
extern UsbDacDetail  g_dac_detail;
extern int           g_dac_detail_scroll;
extern int           g_usb_sel, g_usb_prev_scr;
extern const char   *music_root;
extern int           q_kind;
extern char          q_pl_name[64], rs_pl_name[64];
extern char          q_folder_dir[512], rs_folder_dir[512];
extern int           rs_valid, rs_kind, rs_shuffle, rs_repeat;
extern double        rs_pos;
extern char          rs_path[512];
extern Uint32        last_input;
extern int           usb_on, usb_dirty;
extern int           g_usb_toggling;
extern int           vis_mode;
extern int           g_sleep_mode;
extern Uint32        g_sleep_end_ms;
extern Lyrics        g_lrc;
extern int           g_lrc_song, g_lrc_view, g_lrc_scroll;
extern float         g_lrc_offset;
extern int           g_usb_launching, g_usb_launch_enter_scr;
extern volatile int  g_tag_saving;
extern volatile int  g_tag_save_rc;
extern char          g_tag_save_err[160];
extern pthread_t     g_tag_thr;
extern int           g_tag_thr_active;
extern char          g_dir_stack[8][512];
extern FolderEntry  *g_fent;
extern int           g_nfent;
extern char          g_fent_dir[512];
extern char          g_jump_char[8];
extern Uint32        g_jump_t;
extern Snap          sn;
extern Uint32        ev_base;
extern int           g_cols, g_rows, g_T, g_gx, g_x0, g_rowh, g_vis, g_lrow, g_lvis;

/* Playlists (owned by playlist.c) */
extern Playlist *pls;
extern int       npl;
extern int      *plv_song, *plv_pi;
extern int       plv_n;

/* Browse view stack (owned by scr_browse.c) */
extern View vs[8], saved_root[NTABS];
extern int  vd, tab;

/* Seek debounce state (owned by scr_now.c) */
extern int    g_seek_pending;
extern int    g_seek_song;
extern double g_seek_target;

/* Toast state (owned by ui_widgets.c) */
extern char   toast_msg[120];
extern Uint32 toast_t;

/* Status bar (owned by sys_status.c) */
extern int bat_pct, bat_chg;

/* ============================ Module Prototypes ============================ */
/* ui/ui_gfx.c */
uint32_t fnv1a_str(const char *s);
int      chain_width(int f, const char *s);
void     tc_clear(void);
int      draw_text_a(int f, const char *s, int x, int y, int maxw, int align, SDL_Color c, int alpha);
int      draw_text(int f, const char *s, int x, int y, int maxw, int align, SDL_Color c);
int      draw_text_vcenter_a(int f, const char *s, int x, int box_y, int box_h, int maxw, int align, SDL_Color c, int alpha);
int      draw_text_vcenter(int f, const char *s, int x, int box_y, int box_h, int maxw, int align, SDL_Color c);
int      draw_text_marquee(int f, const char *s, int x, int y, int maxw, SDL_Color c);
int      draw_text_wrap(int f, const char *s, int x, int y, int w, int maxh, SDL_Color c);
void     fill(int x, int y, int w, int h, int r, int g, int b, int a);
void     circle_a(int cx, int cy, int rad, int r, int g, int b, int a);
void     circle(int cx, int cy, int rad, int r, int g, int b);
void     tri_a(int cx, int cy, int h, int dir, int r, int g, int b, int a);
void     tri(int cx, int cy, int h, int dir, int r, int g, int b);
void     fill_round(int x, int y, int w, int h, int rad, int r, int g, int b, int a);
void     draw_round_outline(int x, int y, int w, int h, int rad, int thick, int r, int g, int b, int a);
void     draw_round_glow(int x, int y, int w, int h, int rad, int spread, int r, int g, int b, int a);
void     draw_placeholder(int x, int y, int s, int rad);
void     fmt_time(double s, char *o);
void     glow_target(uint32_t c);
void     glow_step(void);
int      grad_on(void);
void     grad_rgb(float t, int *r, int *g, int *b);
void     glow_round(int x, int y, int w, int h, int r);
void     glow_rect(int x, int y, int w, int h);
void     draw_big_glow(int cx, int cy, int Ts, float amt);
void     themes_init(void);
const char *theme_alias(const char *n);
uint32_t pick_color(uint32_t art);
void     theme_rgb(int kind, int dr, int dg, int db, int *r, int *g, int *b);
int      gfx_init(void);
void     gfx_shutdown(void);

/* ui/ui_widgets.c */
void ui_toast(const char *m);
void draw_toast(void);
void draw_scrollbar(int x, int y, int h, float top_pos, int vis_count, int total_count);
void draw_footer_pills_a(const char *hint, int y_bar, int bar_h, int draw_bg, int alpha);
void draw_footer(const char *hint);
void draw_title_header(const char *title, const char *right);
int  draw_pill_badge(int x, int y, int maxw, const char *txt, SDL_Color fg,
                     int bg_r, int bg_g, int bg_b, int bg_a,
                     int bd_r, int bd_g, int bd_b, int bd_a);
void draw_card_frame(int x, int y, int w, int h, int rad, int sel,
                     int br, int bg_, int bb, int ar, int ag, int ab);
void kbd_box(const Kbd *k, int x, int y, int w, int h, int focused, const char *placeholder);
void kbd_draw(const Kbd *k, int x0, int y0, int kw, int kh, int focused, const char *a3, const char *a4);
int  kbd_press(Kbd *k, int bt, int edges);

/* Reusable multi-option popup picker modal (owned by ui/ui_widgets.c) */
#define OPT_POPUP_MAX 24
void opt_popup_open(int tag, const char *title, const char *const *labels, int count, int cur_idx);
int  opt_popup_is_open(void);
int  opt_popup_tag(void);
void opt_popup_close(void);
void opt_popup_draw(void);
int  opt_popup_press(int bt, int *out_idx); /* 1=confirmed, -1=cancelled, 0=nav */

/* ui/art_loader.c (P7: worker-side pixel ops, upload cap, O(150) LRU) */
void     art_loader_start(void);
void     art_loader_stop(void);
void     art_loader_quiesce(void);
void     art_loader_clear_thumbs(void);
void     art_loader_thumbs_realloc(void);
void     art_loader_gfx_shutdown(void);
void     art_loader_free_all(void);
int      art_loader_poll(void);
int      art_loader_busy(void);
void     request_thumb(int song, int size);
void     request_now(int song, int size);
int      now_art_size(void);
void     update_now_art(int song);
uint32_t th_color(int song);

/* ui/visualizer.c */
void vis_lut_init(void);
void thick_line(int x0, int y0, int x1, int y1, float nx, float ny);
void draw_visualizer(int cx, int cy, int A);

/* app/playlist.c */
void pl_save(void);
void pl_load(void);
int  pl_new(const char *name);
int  pl_add_path(int pi, const char *path);
void pl_remove_at(int pi, int j);
void pl_delete(int pi);
void pl_free_all(void);
void plv_rebuild(int pi);
void fav_invalidate(void);
int  fav_is_song(int song);
int  fav_toggle_song(int song);

/* app/config.c */
void load_buttons(void);
void settings_save(void);
void settings_load(void);
void resume_save(void);
void resume_load(void);
void resume_tick(void);

/* app/sys_status.c */
void bat_update(void);
void radio_update(void);
int  draw_clock_battery(void);
void sys_status_gfx_shutdown(void);
void alog(const char *fmt, ...);
void cpu_state(char *out, size_t n);
void led_tick(void);

/* app/input_ctl.c */
void input_threads_start(void);
void input_threads_stop(void);
int  any_held(void);
void input_reset_state(void);
void input_poll_repeat(Uint32 now);
void handle_cmd(const char *s);
void process_event(const SDL_Event *e);
void press(int bt);
void osd_toast(const char *text);

/* app/app_actions.c */
void        wake(void);
void        screen_off_enter(void);
void        close_all_modals_safe(void);
void        enter_bg(void);
void        leave_bg(void);
void        usb_toggle(void);
void        usb_toggle_poll(Uint32 now);
void        rescan_library(void);
void        scan_cb(int n);
void        play_album_seek(int album, int track, double seek);
void        play_album(int album, int track);
void        resume_playback(void);
void        open_album_of(int song);
const char *sleep_mode_label(int m);
void        sleep_set_mode(int m);
void        sleep_fmt_badge(Uint32 now, char *out, size_t n);
void        sleep_tick(Uint32 now);
void        lyrics_sync_for_song(int song);
void        folder_invalidate(void);
void        folder_ensure_loaded(const char *rel_dir);
void        sync_builtin_eq_bypass(void);
float       app_base_master_gain(void);
void        sync_bt_master_gain(void);
void        set_bluealsa_bg_yield(int enable);
void        apply_usb_audio_route(int force_pause);
void        set_dim_mode_with_eq(int on);

/* screens/ (A8: ScreenOps + unified screen modules) */
extern const ScreenOps *const g_screens[SCR_COUNT];
extern int ds;
void cleanup(void);

/* scr_browse.c */
void grid_layout(void);
void reset_roots(void);
int  on_dl(void);
int  mini_bar_active(void);
int  view_n(const View *v);
int  album_of(const View *v, int i);
int  song_of(const View *v, int i);
int  browse_visible_rows(void);
void switch_tab(int d);
void draw_header(const View *v, int n);
void draw_browse(void);
void browse_press(int bt);
void plname_open(int song, int ret);
void draw_plname(void);
void plname_press(int bt);

/* scr_now.c */
void seek_cancel(void);
void seek_queue_delta(double delta);
void seek_commit_if_due(Uint32 now);
void draw_now(void);
void now_press(int bt);

/* scr_dl.c */
void dl_flash_msg(const char *m);
int  dl_has_flash(void);
void draw_dl(void);
void dl_press(int bt);

/* scr_search.c */
void search_reset(void);
void search_open(void);
int  search_selected_song(void);
void search_poll_debounce(Uint32 now);
void draw_search(void);
void search_press(int bt);

/* scr_eq.c */
void draw_eq(void);
void eq_press(int bt);

/* scr_tags.c */
void tags_open_song(int song);
void tags_save_finish(void);
void draw_tags(void);
void tags_press(int bt);

/* scr_usb.c */
void open_usb_dac_detail(void);
void draw_usb_audio(void);
void usb_audio_press(int bt);
void draw_usb_dac_detail(void);
void usb_dac_detail_press(int bt);

/* scr_hw.c */
void hw_screen_open(int initial_tab);
void draw_hw_screen(void);
void hw_screen_press(int bt);

/* ui_menu.c */
void open_menu(void);
void draw_menu(void);
void menu_press(int bt);
void draw_poweroff_modal(void);
void poweroff_modal_press(int bt);

#endif /* SONATA_APP_STATE_H */
