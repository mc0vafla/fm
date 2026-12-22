#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>
#include <gtk/gtk.h>
#include <gio/gio.h>
#include <gdk/gdkkeysyms.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <errno.h>
#include <unistd.h>
#include <mntent.h>
#include <limits.h>
#include <pthread.h>
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdbool.h>
#include <strings.h>

typedef enum {
    VIEW_MODE_LIST,
    VIEW_MODE_ICONS
} ViewMode;

typedef enum {
    SORT_NAME_ASC,
    SORT_NAME_DESC,
    SORT_SIZE,
    SORT_TIME
} SortMode;

enum {
    COL_PIXBUF,
    COL_NAME,
    COL_DISPLAY_NAME,
    COL_SIZE,
    COL_IS_DIR,
    COL_FULL_PATH,
    NUM_COLS
};

typedef enum {
    ACT_OPEN,
    ACT_NEW_FILE,
    ACT_NEW_DIR,
    ACT_RENAME,
    ACT_TRASH,
    ACT_COPY,
    ACT_CUT,
    ACT_PASTE,
    ACT_UNDO,
    ACT_TERM,
    ACT_UP,
    ACT_HOME,
    ACT_BACK,
    ACT_FORWARD,
    ACT_REFRESH,
    ACT_HIDDEN,
    ACT_FOCUS_PATH,
    ACT_SEARCH_BROOT,
    ACT_SEARCH_CONTENT,
    ACT_DISK_USAGE,
    ACT_SETTINGS,
    ACT_CUSTOM_MENU_CFG,
    ACT_VIEW_LIST,
    ACT_VIEW_ICONS,
    ACT_SORT_NAME,
    ACT_SORT_SIZE,
    ACT_SORT_TIME,
    ACT_PIN_CURRENT,
    ACT_COUNT
} ActionId;

typedef struct {
    const char *id;
    const char *label;
    guint keyval;
    GdkModifierType mods;
} Keybind;

typedef enum {
    UNDO_TRASH,
    UNDO_MOVE,
    UNDO_COPY,
    UNDO_RENAME,
    UNDO_CREATE,
    UNDO_RESTORE
} UndoType;

typedef struct {
    UndoType type;
    char *src;
    char *dst;
} UndoOp;

typedef struct {
    char *name;
    char *command;
} CustomAction;

typedef struct {
    char *full_path;
    int icon_size;
    int row_idx;
    guint gen_id;
} ThumbnailTask;

typedef struct {
    char *name;
    char *sort_key;
    char *full_path;
    char *orig_path;
    char *deletion_date;
    goffset size;
    gint64 mtime;
    gboolean is_dir;
    GdkPixbuf *cached_icon;
} DirEntryItem;

typedef struct {
    GtkWidget *window;
    GtkWidget *path_entry;
    GtkWidget *content_stack;
    GtkWidget *tree_view;
    GtkWidget *icon_view;
    GtkListStore *list_store;
    GtkWidget *bookmarks_box;
    GtkWidget *status_label;

    char *current_dir;
    gboolean show_hidden;
    char *terminal_cmd;
    ViewMode view_mode;
    SortMode sort_mode;
    int icon_size;

    GList *current_entries;
    GList *history_back;
    GList *history_fwd;
    GList *clipboard_paths;
    gboolean clipboard_is_cut;
    GList *undo_stack;
    GList *custom_actions;

    char search_query[256];

    Keybind binds[ACT_COUNT];
    char *config_path;
    GThreadPool *thread_pool;
    guint generation_id;

    GHashTable *icon_cache;
    GFileMonitor *dir_monitor;
    guint dir_monitor_debounce_id;
    GCancellable *dir_load_cancellable;
    guint dir_load_gen;
    char *pending_select_path;

    GCancellable *status_dir_cancellable;
    guint status_dir_gen;
    char *cached_free_space_dir;
    char *cached_free_space_str;

    GHashTable *entry_map;
    GHashTable *row_idx_map;
    GHashTable *thumb_queued_set;
    GMutex pixbuf_mutex;
    GAsyncQueue *thumb_result_queue;
    gint thumb_flush_scheduled;
    int viewport_start;
    int viewport_end;
    guint scroll_thumb_debounce_id;
    guint zoom_debounce_id;
    gint active_ffmpeg_count;
    gint max_ffmpeg_count;
    GMutex ffmpeg_mutex;
    GCond ffmpeg_cond;

    GtkWidget *tree_scroll;
    GtkWidget *icon_scroll;
    GtkWidget *mounts_box;
    GtkWidget *trash_sidebar_icon;
    guint trash_check_gen;
    guint bookmarks_gen;
    char *startup_dir;

    gboolean is_quitting;
    pthread_mutex_t state_mutex;
} AppState;

static AppState app = {0};

static void set_status(const char *fmt, ...);
static void set_status_markup(const char *fmt, ...);
static void free_string_list(GList **list);
static char *format_size(goffset size, gboolean is_dir);
static GList *get_selected_paths(void);
static void refresh_dir(void);
static void populate_view_from_entries(void);
static void navigate_to(const char *path, gboolean record_history);
static void navigate_and_select(const char *dir_path, const char *select_full_path);
static void execute_action(ActionId act);
static void open_settings_dialog(void);
static void open_custom_actions_dialog(void);
static void open_broot_search_dialog(void);
static void open_ripgrep_search_dialog(void);
static void open_disk_usage_dialog(void);
static void load_bookmarks(void);
static void switch_view_mode(ViewMode mode);
static void update_status_bar_info(void);
static void save_config(void);
static void open_file_or_binary(const char *path);
static void open_currently_selected(void);
static void open_file_properties_dialog(const char *path);
static void on_menu_properties(GtkMenuItem *item, gpointer data);
static void on_menu_delete_permanently(GtkMenuItem *item, gpointer data);
static void on_menu_restore_from_trash(GtkMenuItem *item, gpointer data);
static void unpin_path_from_bookmarks(const char *path);
static gboolean is_path_in_gtk_bookmarks(const char *path);
static void add_sidebar_item(const char *label, const char *path, const char *icon_name, gboolean is_trash, gboolean is_mount, GMount *mount);
static void push_undo(UndoType type, const char *src, const char *dst);
static void free_undo_op(UndoOp *op);
static char *find_latest_in_trash(const char *orig_path);
static void on_view_drag_data_received(GtkWidget *widget, GdkDragContext *context, gint x, gint y, GtkSelectionData *selection_data, guint info, guint time, gpointer user_data);
static gboolean handle_context_menu(GdkEventButton *ev, gboolean is_row);
static void go_back(void);
static void go_forward(void);
static void setup_dir_monitor(const char *path);
static GdkPixbuf *get_cached_icon_by_ext(gboolean is_dir, const char *name, int size);
static void schedule_visible_thumbnails(void);
static void cancel_dir_load(void);

static gboolean is_in_trash(void) {
    return app.current_dir && g_str_has_prefix(app.current_dir, "trash:///");
}

static char *get_local_trash_files_dir(void) {
    return g_build_filename(g_get_user_data_dir(), "Trash", "files", NULL);
}

static char *get_local_trash_info_dir(void) {
    return g_build_filename(g_get_user_data_dir(), "Trash", "info", NULL);
}

static const unsigned char g_ascii_lower_lut[256] = {
    0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,
    16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,
    32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,
    48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63,
    64,'a','b','c','d','e','f','g','h','i','j','k','l','m','n','o',
    'p','q','r','s','t','u','v','w','x','y','z',91,92,93,94,95,
    96,'a','b','c','d','e','f','g','h','i','j','k','l','m','n','o',
    'p','q','r','s','t','u','v','w','x','y','z',123,124,125,126,127,
    128,129,130,131,132,133,134,135,136,137,138,139,140,141,142,143,
    144,145,146,147,148,149,150,151,152,153,154,155,156,157,158,159,
    160,161,162,163,164,165,166,167,168,169,170,171,172,173,174,175,
    176,177,178,179,180,181,182,183,184,185,186,187,188,189,190,191,
    192,193,194,195,196,197,198,199,200,201,202,203,204,205,206,207,
    208,209,210,211,212,213,214,215,216,217,218,219,220,221,222,223,
    224,225,226,227,228,229,230,231,232,233,234,235,236,237,238,239,
    240,241,242,243,244,245,246,247,248,249,250,251,252,253,254,255
};

static inline void append_markup_escaped_n(GString *out, const char *s, size_t len) {
    size_t start = 0;
    for (size_t i = 0; i < len; i++) {
        const char *rep = NULL;
        switch (s[i]) {
            case '&':  rep = "&amp;";  break;
            case '<':  rep = "&lt;";   break;
            case '>':  rep = "&gt;";   break;
            case '"':  rep = "&quot;"; break;
            case '\'': rep = "&apos;"; break;
            default:   break;
        }
        if (rep) {
            if (i > start) g_string_append_len(out, s + start, (gssize)(i - start));
            g_string_append(out, rep);
            start = i + 1;
        }
    }
    if (len > start) g_string_append_len(out, s + start, (gssize)(len - start));
}

typedef struct {
    gunichar q_chars[256];
    unsigned char ascii_q[256];
    int q_len;
    gboolean case_sensitive;
    gboolean is_ascii;
    gboolean has_slash;
} BrootQuery;

static gboolean broot_query_init(BrootQuery *q, const char *query) {
    q->q_len = 0;
    q->case_sensitive = FALSE;
    q->is_ascii = TRUE;
    q->has_slash = FALSE;
    if (!query || !*query) return FALSE;

    for (const char *p = query; *p; p = g_utf8_next_char(p)) {
        unsigned char b = (unsigned char)*p;
        if (b == '/') q->has_slash = TRUE;
        if (b >= 0x80) {
            q->is_ascii = FALSE;
            gunichar uc = g_utf8_get_char(p);
            if (g_unichar_isupper(uc)) q->case_sensitive = TRUE;
        } else if (b >= 'A' && b <= 'Z') {
            q->case_sensitive = TRUE;
        }
    }

    int len = 0;
    if (q->is_ascii) {
        for (const unsigned char *p = (const unsigned char *)query; *p && len < 256; p++) {
            unsigned char c = q->case_sensitive ? *p : g_ascii_lower_lut[*p];
            q->ascii_q[len] = c;
            q->q_chars[len] = (gunichar)c;
            len++;
        }
    } else {
        for (const char *p = query; *p && len < 256; p = g_utf8_next_char(p)) {
            gunichar uc = g_utf8_get_char(p);
            q->q_chars[len++] = q->case_sensitive ? uc : g_unichar_tolower(uc);
        }
    }
    q->q_len = len;
    return len > 0;
}

static int broot_fuzzy_score_q(const BrootQuery *q, const char *target, int *match_positions, int max_positions, int *out_count) {
    if (out_count) *out_count = 0;
    if (!q || q->q_len == 0 || !target || !*target) return 0;

    int pos_buf[256];
    int q_len = q->q_len;
    gboolean want_pos = (match_positions != NULL && out_count != NULL);

    if (q->is_ascii) {
        const unsigned char *tp = (const unsigned char *)target;
        int qi = 0;
        int prev_match_byte = -1;
        int consecutive = 0;
        int score = 0;
        int first_pos = -1;
        unsigned char prev_c = 0;
        gboolean fell_back = FALSE;

        for (int i = 0; tp[i] && qi < q_len; i++) {
            unsigned char c = tp[i];
            if (c >= 0x80) {
                fell_back = TRUE;
                break;
            }
            unsigned char cmp_c = q->case_sensitive ? c : g_ascii_lower_lut[c];
            if (cmp_c == q->ascii_q[qi]) {
                if (first_pos < 0) first_pos = i;
                if (want_pos) pos_buf[qi] = i;
                score += 10;
                if (i == 0) {
                    score += 35;
                } else if (prev_c == '/' || prev_c == '_' || prev_c == '-' || prev_c == '.' || prev_c == ' ') {
                    score += 25;
                } else if ((prev_c >= 'a' && prev_c <= 'z') && (c >= 'A' && c <= 'Z')) {
                    score += 20;
                }
                if (prev_match_byte >= 0 && i == prev_match_byte + 1) {
                    consecutive++;
                    score += 15 + consecutive * 5;
                } else {
                    consecutive = 0;
                    if (prev_match_byte >= 0) {
                        int gap = i - prev_match_byte;
                        score -= (gap > 20 ? 20 : gap);
                    }
                }
                prev_match_byte = i;
                qi++;
            }
            prev_c = c;
        }

        if (!fell_back) {
            if (qi < q_len) return 0;
            int total_len = (prev_match_byte >= 0) ? prev_match_byte + 1 : 0;
            while (tp[total_len]) total_len++;
            if (first_pos == 0) {
                score += 40;
                if (consecutive == q_len - 1 && total_len == q_len) {
                    score += 200;
                }
            }
            score -= (total_len / 4);
            if (score < 1) score = 1;
            if (want_pos) {
                int copy_n = (q_len < max_positions) ? q_len : max_positions;
                memcpy(match_positions, pos_buf, sizeof(int) * (size_t)copy_n);
                *out_count = copy_n;
            }
            return score;
        }
    }

    const char *t_ptr = target;
    int qi = 0;
    int prev_match_byte = -1;
    int prev_char_bytes = 0;
    int consecutive = 0;
    int score = 0;
    int t_char_idx = 0;
    int first_pos = -1;
    gunichar prev_uc = 0;

    while (*t_ptr && qi < q_len) {
        const char *next = g_utf8_next_char(t_ptr);
        int char_bytes = (int)(next - t_ptr);
        gunichar uc = g_utf8_get_char(t_ptr);
        gunichar cmp_uc = q->case_sensitive ? uc : g_unichar_tolower(uc);
        int byte_off = (int)(t_ptr - target);

        if (cmp_uc == q->q_chars[qi]) {
            if (first_pos < 0) first_pos = byte_off;
            if (want_pos) pos_buf[qi] = byte_off;
            score += 10;

            if (t_char_idx == 0) {
                score += 35;
            } else if (prev_uc == '/' || prev_uc == '_' || prev_uc == '-' || prev_uc == '.' || prev_uc == ' ') {
                score += 25;
            } else if (g_unichar_islower(prev_uc) && g_unichar_isupper(uc)) {
                score += 20;
            }

            if (prev_match_byte >= 0 && byte_off == prev_match_byte + prev_char_bytes) {
                consecutive++;
                score += 15 + consecutive * 5;
            } else {
                consecutive = 0;
                if (prev_match_byte >= 0) {
                    int gap = byte_off - prev_match_byte;
                    score -= (gap > 20 ? 20 : gap);
                }
            }

            prev_match_byte = byte_off;
            prev_char_bytes = char_bytes;
            qi++;
        }

        prev_uc = uc;
        t_ptr = next;
        t_char_idx++;
    }

    if (qi < q_len) return 0;

    if (first_pos == 0) {
        score += 40;
        if (consecutive == q_len - 1 && *t_ptr == '\0') {
            score += 200;
        }
    }

    const char *end_ptr = t_ptr;
    while (*end_ptr) end_ptr++;
    int total_len = (int)(end_ptr - target);
    score -= (total_len / 4);
    if (score < 1) score = 1;

    if (want_pos) {
        int copy_n = (q_len < max_positions) ? q_len : max_positions;
        memcpy(match_positions, pos_buf, sizeof(int) * (size_t)copy_n);
        *out_count = copy_n;
    }

    return score;
}

static char *build_highlighted_markup(const char *text, const int *match_positions, int match_count) {
    if (!text) return g_strdup("");
    if (!match_positions || match_count <= 0) {
        return g_markup_escape_text(text, -1);
    }

    size_t tlen = strlen(text);
    GString *out = g_string_sized_new(tlen + (size_t)match_count * 48 + 16);
    const char *p = text;
    int mi = 0;

    while (*p) {
        int byte_off = (int)(p - text);
        const char *next = g_utf8_next_char(p);
        size_t char_bytes = (size_t)(next - p);

        if (mi < match_count && byte_off == match_positions[mi]) {
            g_string_append(out, "<span foreground=\"#d87a7a\" weight=\"bold\">");
            append_markup_escaped_n(out, p, char_bytes);
            g_string_append(out, "</span>");
            mi++;
        } else {
            append_markup_escaped_n(out, p, char_bytes);
        }

        p = next;
    }

    return g_string_free(out, FALSE);
}

typedef struct {
    GtkWidget *dialog;
    GtkWidget *progress_bar;
    GPid pid;
    guint timeout_id;
    char *success_message;
} ProgressCtx;

static gboolean on_progress_tick(gpointer user_data) {
    ProgressCtx *ctx = user_data;
    if (!ctx || !ctx->progress_bar) return G_SOURCE_REMOVE;

    gtk_progress_bar_pulse(GTK_PROGRESS_BAR(ctx->progress_bar));

    int status = 0;
    pid_t result = waitpid(ctx->pid, &status, WNOHANG);
    if (result != 0) {
        if (ctx->dialog && GTK_IS_WIDGET(ctx->dialog)) {
            gtk_widget_destroy(ctx->dialog);
        }
        g_spawn_close_pid(ctx->pid);
        refresh_dir();
        if (ctx->success_message) {
            set_status("%s", ctx->success_message);
            g_free(ctx->success_message);
        }
        g_free(ctx);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void run_command_with_progress(const char *title, const char *cmd, const char *success_msg) {
    GError *err = NULL;
    gchar **argv = NULL;
    if (!g_shell_parse_argv(cmd, NULL, &argv, &err)) {
        set_status("Command parse error: %s", err ? err->message : "");
        if (err) g_error_free(err);
        return;
    }

    GPid pid = 0;
    if (!g_spawn_async(app.current_dir, argv, NULL, G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_SEARCH_PATH, NULL, NULL, &pid, &err)) {
        set_status("Spawn error: %s", err ? err->message : "");
        if (err) g_error_free(err);
        g_strfreev(argv);
        return;
    }
    g_strfreev(argv);

    GtkWidget *dlg = gtk_dialog_new();
    gtk_window_set_transient_for(GTK_WINDOW(dlg), GTK_WINDOW(app.window));
    gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_title(GTK_WINDOW(dlg), title);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 350, 100);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(content), 16);
    gtk_box_set_spacing(GTK_BOX(content), 12);

    GtkWidget *lbl = gtk_label_new("Processing, please wait...");
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    GtkWidget *pbar = gtk_progress_bar_new();

    gtk_box_pack_start(GTK_BOX(content), lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), pbar, FALSE, FALSE, 0);
    gtk_widget_show_all(dlg);

    ProgressCtx *ctx = g_new0(ProgressCtx, 1);
    ctx->dialog = dlg;
    ctx->progress_bar = pbar;
    ctx->pid = pid;
    ctx->success_message = success_msg ? g_strdup(success_msg) : NULL;
    ctx->timeout_id = g_timeout_add(100, on_progress_tick, ctx);
}

static char *format_size(goffset size, gboolean is_dir) {
    if (is_dir) return g_strdup("<DIR>");
    if (size < 1024) return g_strdup_printf("%ld B", (long)size);
    if (size < 1024 * 1024) return g_strdup_printf("%.1f K", size / 1024.0);
    if (size < 1024 * 1024 * 1024) return g_strdup_printf("%.1f M", size / (1024.0 * 1024.0));
    return g_strdup_printf("%.1f G", size / (1024.0 * 1024.0 * 1024.0));
}

static char *get_free_space_string(const char *path) {
    struct statvfs stat;
    const char *target = (path && !g_str_has_prefix(path, "trash:///")) ? path : g_get_home_dir();
    if (statvfs(target, &stat) == 0) {
        guint64 free_space = (guint64)stat.f_bavail * (guint64)stat.f_frsize;
        return format_size(free_space, FALSE);
    }
    return NULL;
}

static GList *get_selected_paths(void) {
    GList *paths = NULL;
    pthread_mutex_lock(&app.state_mutex);

    if (app.view_mode == VIEW_MODE_LIST) {
        if (!app.tree_view || !GTK_IS_TREE_VIEW(app.tree_view) || !gtk_widget_get_realized(app.tree_view)) {
            pthread_mutex_unlock(&app.state_mutex);
            return NULL;
        }
        GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(app.tree_view));
        if (!sel) {
            pthread_mutex_unlock(&app.state_mutex);
            return NULL;
        }

        GtkTreeModel *model = NULL;
        GList *rows = gtk_tree_selection_get_selected_rows(sel, &model);
        if (!rows || !model || !GTK_IS_TREE_MODEL(model)) {
            if (rows) g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
            pthread_mutex_unlock(&app.state_mutex);
            return NULL;
        }
        for (GList *l = rows; l != NULL; l = l->next) {
            GtkTreeIter iter;
            if (gtk_tree_model_get_iter(model, &iter, l->data)) {
                char *full_path = NULL;
                gtk_tree_model_get(model, &iter, COL_FULL_PATH, &full_path, -1);
                if (full_path) paths = g_list_prepend(paths, full_path);
            }
        }
        g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
    } else {
        if (!app.icon_view || !GTK_IS_ICON_VIEW(app.icon_view) || !gtk_widget_get_realized(app.icon_view)) {
            pthread_mutex_unlock(&app.state_mutex);
            return NULL;
        }
        GtkIconView *iv = GTK_ICON_VIEW(app.icon_view);
        if (!gtk_icon_view_get_model(iv)) {
            pthread_mutex_unlock(&app.state_mutex);
            return NULL;
        }
        GList *items = gtk_icon_view_get_selected_items(iv);
        if (!items) {
            pthread_mutex_unlock(&app.state_mutex);
            return NULL;
        }

        GtkTreeModel *model = gtk_icon_view_get_model(iv);
        if (!model || !GTK_IS_TREE_MODEL(model)) {
            g_list_free_full(items, (GDestroyNotify)gtk_tree_path_free);
            pthread_mutex_unlock(&app.state_mutex);
            return NULL;
        }

        for (GList *l = items; l != NULL; l = l->next) {
            GtkTreeIter iter;
            if (gtk_tree_model_get_iter(model, &iter, l->data)) {
                char *full_path = NULL;
                gtk_tree_model_get(model, &iter, COL_FULL_PATH, &full_path, -1);
                if (full_path) paths = g_list_prepend(paths, full_path);
            }
        }
        g_list_free_full(items, (GDestroyNotify)gtk_tree_path_free);
    }
    pthread_mutex_unlock(&app.state_mutex);
    return g_list_reverse(paths);
}

static gboolean clear_selection_if_any(void) {
    GtkTreeSelection *tree_sel = NULL;
    GtkIconView *iv = NULL;
    gboolean had_selection = FALSE;

    pthread_mutex_lock(&app.state_mutex);
    if (app.view_mode == VIEW_MODE_LIST) {
        if (app.tree_view && GTK_IS_TREE_VIEW(app.tree_view)) {
            tree_sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(app.tree_view));
            if (tree_sel && gtk_tree_selection_count_selected_rows(tree_sel) > 0) {
                had_selection = TRUE;
            } else {
                tree_sel = NULL;
            }
        }
    } else {
        if (app.icon_view && GTK_IS_ICON_VIEW(app.icon_view)) {
            iv = GTK_ICON_VIEW(app.icon_view);
            GList *items = gtk_icon_view_get_selected_items(iv);
            if (items) {
                had_selection = TRUE;
                g_list_free_full(items, (GDestroyNotify)gtk_tree_path_free);
            } else {
                iv = NULL;
            }
        }
    }
    pthread_mutex_unlock(&app.state_mutex);

    if (!had_selection) {
        return FALSE;
    }

    if (tree_sel) {
        gtk_tree_selection_unselect_all(tree_sel);
    } else if (iv) {
        gtk_icon_view_unselect_all(iv);
    }

    update_status_bar_info();
    return TRUE;
}

static GFile *make_gfile(const char *path_or_uri) {
    if (!path_or_uri) return NULL;
    if (g_str_has_prefix(path_or_uri, "trash:///")) {
        return g_file_new_for_uri(path_or_uri);
    }
    return g_file_new_for_path(path_or_uri);
}

typedef struct {
    char *dir_path;
    char *base_name;
    char *free_space;
    int items_count;
    guint gen_id;
    GCancellable *cancellable;
    guint64 total_size;
    guint64 total_items;
} StatusDirSizeTask;

static void status_scan_dir_fast(const char *root_path, GCancellable *cancel, guint64 *out_size, guint64 *out_items) {
    if (!root_path || g_cancellable_is_cancelled(cancel)) return;

    GPtrArray *stack = g_ptr_array_new();
    g_ptr_array_add(stack, g_strdup(root_path));

    while (stack->len > 0 && !g_cancellable_is_cancelled(cancel)) {
        char *cur_dir = g_ptr_array_index(stack, stack->len - 1);
        stack->len--;

        DIR *dir = opendir(cur_dir);
        if (dir) {
            int dfd = dirfd(dir);
            size_t cur_len = strlen(cur_dir);
            gboolean cur_has_slash = (cur_len > 0 && cur_dir[cur_len - 1] == '/');
            struct dirent *ent;
            while ((ent = readdir(dir)) != NULL) {
                if (g_cancellable_is_cancelled(cancel)) break;
                const char *name = ent->d_name;
                if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) continue;

                unsigned char dt = ent->d_type;
                if (dt == DT_DIR) {
                    (*out_items)++;
                    if (*out_items < 50000) {
                        size_t nlen = strlen(name);
                        char *child = g_malloc(cur_len + (cur_has_slash ? 0 : 1) + nlen + 1);
                        memcpy(child, cur_dir, cur_len);
                        size_t off = cur_len;
                        if (!cur_has_slash) child[off++] = '/';
                        memcpy(child + off, name, nlen + 1);
                        g_ptr_array_add(stack, child);
                    }
                } else {
                    struct stat st;
                    if (fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
                        (*out_items)++;
                        if (S_ISDIR(st.st_mode)) {
                            if (*out_items < 50000) {
                                size_t nlen = strlen(name);
                                char *child = g_malloc(cur_len + (cur_has_slash ? 0 : 1) + nlen + 1);
                                memcpy(child, cur_dir, cur_len);
                                size_t off = cur_len;
                                if (!cur_has_slash) child[off++] = '/';
                                memcpy(child + off, name, nlen + 1);
                                g_ptr_array_add(stack, child);
                            }
                        } else if (S_ISREG(st.st_mode)) {
                            *out_size += (guint64)st.st_size;
                        }
                    }
                }
                if (*out_items >= 50000) break;
            }
            closedir(dir);
        }
        g_free(cur_dir);
        if (*out_items >= 50000) break;
    }

    for (guint i = 0; i < stack->len; i++) {
        g_free(g_ptr_array_index(stack, i));
    }
    g_ptr_array_free(stack, TRUE);
}

static gboolean apply_status_dir_size_idle(gpointer data) {
    StatusDirSizeTask *task = data;
    if (!app.is_quitting &&
        !g_cancellable_is_cancelled(task->cancellable) &&
        task->gen_id == app.status_dir_gen &&
        app.search_query[0] == '\0' &&
        app.window && gtk_widget_get_realized(app.window)) {
        char *sz_str = format_size((goffset)task->total_size, FALSE);
        set_status("Selected: %s (%s, %llu items) | Free space: %s | Items: %d",
                   task->base_name ? task->base_name : "",
                   sz_str,
                   (unsigned long long)task->total_items,
                   task->free_space ? task->free_space : "N/A",
                   task->items_count);
        g_free(sz_str);
    }
    g_object_unref(task->cancellable);
    g_free(task->dir_path);
    g_free(task->base_name);
    g_free(task->free_space);
    g_free(task);
    return G_SOURCE_REMOVE;
}

static gpointer status_dir_size_worker(gpointer data) {
    StatusDirSizeTask *task = data;
    status_scan_dir_fast(task->dir_path, task->cancellable, &task->total_size, &task->total_items);
    g_idle_add(apply_status_dir_size_idle, task);
    return NULL;
}

static void cancel_status_dir_scan(void) {
    app.status_dir_gen++;
    if (app.status_dir_cancellable) {
        g_cancellable_cancel(app.status_dir_cancellable);
        g_object_unref(app.status_dir_cancellable);
        app.status_dir_cancellable = NULL;
    }
}

typedef struct {
    char *dir_path;
    char *free_space;
    guint gen_id;
    GCancellable *cancellable;
} FreeSpaceTask;

static gboolean apply_free_space_idle(gpointer data) {
    FreeSpaceTask *task = data;
    if (!app.is_quitting &&
        !g_cancellable_is_cancelled(task->cancellable) &&
        task->gen_id == app.status_dir_gen &&
        app.current_dir && g_strcmp0(app.current_dir, task->dir_path) == 0) {
        g_free(app.cached_free_space_dir);
        g_free(app.cached_free_space_str);
        app.cached_free_space_dir = g_strdup(task->dir_path);
        app.cached_free_space_str = g_strdup(task->free_space ? task->free_space : "N/A");
        update_status_bar_info();
    }
    g_object_unref(task->cancellable);
    g_free(task->dir_path);
    g_free(task->free_space);
    g_free(task);
    return G_SOURCE_REMOVE;
}

static gpointer status_free_space_worker(gpointer data) {
    FreeSpaceTask *task = data;
    if (!g_cancellable_is_cancelled(task->cancellable)) {
        task->free_space = get_free_space_string(task->dir_path);
    }
    g_idle_add(apply_free_space_idle, task);
    return NULL;
}

static void update_status_bar_info(void) {
    if (app.is_quitting || !app.window || !gtk_widget_get_realized(app.window)) return;
    cancel_status_dir_scan();

    int items_count = app.list_store && GTK_IS_TREE_MODEL(app.list_store) ? gtk_tree_model_iter_n_children(GTK_TREE_MODEL(app.list_store), NULL) : 0;

    if (app.search_query[0] != '\0') {
        char *esc_q = g_markup_escape_text(app.search_query, -1);
        set_status_markup("Filter: <span foreground=\"#d87a7a\" font_weight=\"bold\">%s</span> | Matches: %d", esc_q, items_count);
        g_free(esc_q);
        return;
    }

    const char *free_space = "N/A";
    gboolean need_free_space_query = FALSE;
    if (!is_in_trash() && app.current_dir) {
        if (app.cached_free_space_dir && app.cached_free_space_str &&
            g_strcmp0(app.cached_free_space_dir, app.current_dir) == 0) {
            free_space = app.cached_free_space_str;
        } else {
            free_space = "...";
            need_free_space_query = TRUE;
        }
    }

    GList *sel = get_selected_paths();
    guint count = g_list_length(sel);

    if (count == 0) {
        if (is_in_trash()) {
            set_status("Trash | Items: %d", items_count);
        } else {
            set_status("Free space: %s | Items: %d", free_space, items_count);
        }
    } else if (count == 1) {
        const char *path = sel->data;
        DirEntryItem *it = app.entry_map ? g_hash_table_lookup(app.entry_map, path) : NULL;
        if (it) {
            if (it->is_dir) {
                set_status("Selected: %s (...) | Free space: %s | Items: %d",
                           it->name ? it->name : "", free_space, items_count);
                if (!g_str_has_prefix(path, "trash:///")) {
                    app.status_dir_cancellable = g_cancellable_new();
                    StatusDirSizeTask *task = g_new0(StatusDirSizeTask, 1);
                    task->dir_path = g_strdup(path);
                    task->base_name = g_strdup(it->name ? it->name : "");
                    task->free_space = g_strdup(free_space);
                    task->items_count = items_count;
                    task->gen_id = app.status_dir_gen;
                    task->cancellable = g_object_ref(app.status_dir_cancellable);
                    GThread *t = g_thread_new("status-dir-size", status_dir_size_worker, task);
                    if (t) g_thread_unref(t);
                } else {
                    set_status("Selected: %s | Free space: %s | Items: %d",
                               it->name ? it->name : "", free_space, items_count);
                }
            } else {
                char *sz_str = format_size(it->size, FALSE);
                set_status("Selected: %s (%s) | Free space: %s | Items: %d",
                           it->name ? it->name : "", sz_str, free_space, items_count);
                g_free(sz_str);
            }
        }
    } else {
        goffset total_size = 0;
        for (GList *l = sel; l != NULL; l = l->next) {
            const char *p = l->data;
            DirEntryItem *it = app.entry_map ? g_hash_table_lookup(app.entry_map, p) : NULL;
            if (it && !it->is_dir) {
                total_size += it->size;
            }
        }
        char *sz_str = format_size(total_size, FALSE);
        set_status("Selected items: %u (Total size: %s) | Free space: %s | Items: %d", count, sz_str, free_space, items_count);
        g_free(sz_str);
    }

    if (need_free_space_query) {
        if (!app.status_dir_cancellable) {
            app.status_dir_cancellable = g_cancellable_new();
        }
        FreeSpaceTask *fst = g_new0(FreeSpaceTask, 1);
        fst->dir_path = g_strdup(app.current_dir);
        fst->gen_id = app.status_dir_gen;
        fst->cancellable = g_object_ref(app.status_dir_cancellable);
        GThread *t = g_thread_new("status-free-space", status_free_space_worker, fst);
        if (t) g_thread_unref(t);
    }

    free_string_list(&sel);
}

static void free_undo_op(UndoOp *op) {
    if (!op) return;
    g_free(op->src);
    g_free(op->dst);
    g_free(op);
}

static void push_undo(UndoType type, const char *src, const char *dst) {
    UndoOp *op = g_new0(UndoOp, 1);
    op->type = type;
    op->src = src ? g_strdup(src) : NULL;
    op->dst = dst ? g_strdup(dst) : NULL;
    app.undo_stack = g_list_prepend(app.undo_stack, op);
}

static char *find_latest_in_trash(const char *orig_path) {
    if (!orig_path) return NULL;
    char *target_base = g_path_get_basename(orig_path);
    char *trash_files = get_local_trash_files_dir();
    GDir *dir = g_dir_open(trash_files, 0, NULL);
    char *found_path = NULL;
    time_t best_mtime = 0;

    if (dir && target_base) {
        const char *name;
        while ((name = g_dir_read_name(dir)) != NULL) {
            if (g_strcmp0(name, target_base) == 0 || g_str_has_prefix(name, target_base)) {
                char *candidate = g_build_filename(trash_files, name, NULL);
                struct stat st;
                if (lstat(candidate, &st) == 0) {
                    if (!found_path || st.st_mtime >= best_mtime) {
                        best_mtime = st.st_mtime;
                        g_free(found_path);
                        found_path = candidate;
                        continue;
                    }
                }
                g_free(candidate);
            }
        }
        g_dir_close(dir);
    }

    g_free(trash_files);
    g_free(target_base);
    return found_path;
}

static int compare_dir_entries(gconstpointer a, gconstpointer b) {
    const DirEntryItem *ea = a;
    const DirEntryItem *eb = b;

    if (ea->is_dir != eb->is_dir) {
        return ea->is_dir ? -1 : 1;
    }

    switch (app.sort_mode) {
        case SORT_NAME_DESC:
            return g_utf8_collate(eb->name, ea->name);
        case SORT_SIZE:
            if (ea->size != eb->size) return (ea->size > eb->size) ? -1 : 1;
            return g_utf8_collate(ea->name, eb->name);
        case SORT_TIME:
            if (ea->mtime != eb->mtime) return (ea->mtime > eb->mtime) ? -1 : 1;
            return g_utf8_collate(ea->name, eb->name);
        case SORT_NAME_ASC:
        default:
            return g_utf8_collate(ea->name, eb->name);
    }
}

static void free_dir_entry_item(gpointer data) {
    DirEntryItem *item = data;
    if (!item) return;
    g_free(item->name);
    g_free(item->sort_key);
    g_free(item->full_path);
    g_free(item->orig_path);
    g_free(item->deletion_date);
    if (item->cached_icon) g_object_unref(item->cached_icon);
    g_free(item);
}

static gboolean debounce_refresh_cb(gpointer data) {
    (void)data;
    app.dir_monitor_debounce_id = 0;
    if (app.is_quitting) return G_SOURCE_REMOVE;
    refresh_dir();
    if (is_in_trash()) {
        load_bookmarks();
    }
    return G_SOURCE_REMOVE;
}

static void on_dir_monitor_changed(GFileMonitor *monitor, GFile *file, GFile *other_file,
                                   GFileMonitorEvent event_type, gpointer user_data) {
    (void)monitor; (void)file; (void)other_file; (void)user_data;
    if (app.is_quitting) return;
    if (event_type == G_FILE_MONITOR_EVENT_CREATED ||
        event_type == G_FILE_MONITOR_EVENT_DELETED ||
        event_type == G_FILE_MONITOR_EVENT_RENAMED ||
        event_type == G_FILE_MONITOR_EVENT_MOVED_IN ||
        event_type == G_FILE_MONITOR_EVENT_MOVED_OUT) {
        if (app.dir_monitor_debounce_id > 0) {
            g_source_remove(app.dir_monitor_debounce_id);
        }
        app.dir_monitor_debounce_id = g_timeout_add(300, debounce_refresh_cb, NULL);
    }
}

static void setup_dir_monitor(const char *path) {
    if (app.dir_monitor_debounce_id > 0) {
        g_source_remove(app.dir_monitor_debounce_id);
        app.dir_monitor_debounce_id = 0;
    }
    if (app.dir_monitor) {
        g_file_monitor_cancel(app.dir_monitor);
        g_object_unref(app.dir_monitor);
        app.dir_monitor = NULL;
    }

    if (!path) return;

    if (g_str_has_prefix(path, "trash:///")) {
        char *trash_files = get_local_trash_files_dir();
        if (g_file_test(trash_files, G_FILE_TEST_IS_DIR)) {
            GFile *dir_file = g_file_new_for_path(trash_files);
            app.dir_monitor = g_file_monitor_directory(dir_file, G_FILE_MONITOR_NONE, NULL, NULL);
            if (app.dir_monitor) {
                g_signal_connect(app.dir_monitor, "changed", G_CALLBACK(on_dir_monitor_changed), NULL);
            }
            g_object_unref(dir_file);
        }
        g_free(trash_files);
        return;
    }

    if (!g_file_test(path, G_FILE_TEST_IS_DIR)) {
        return;
    }

    GFile *dir_file = g_file_new_for_path(path);
    app.dir_monitor = g_file_monitor_directory(dir_file, G_FILE_MONITOR_NONE, NULL, NULL);
    if (app.dir_monitor) {
        g_signal_connect(app.dir_monitor, "changed", G_CALLBACK(on_dir_monitor_changed), NULL);
    }
    g_object_unref(dir_file);
}

typedef struct {
    DirEntryItem *item;
    int score;
} FilteredEntry;

static int compare_filtered_entries(gconstpointer a, gconstpointer b) {
    const FilteredEntry *fa = a;
    const FilteredEntry *fb = b;
    if (fa->score != fb->score) return (fb->score > fa->score) ? 1 : -1;
    return compare_dir_entries(fa->item, fb->item);
}

static void select_path_in_current_view(const char *select_full_path) {
    if (!select_full_path || !app.list_store || !app.row_idx_map) return;

    gpointer val = g_hash_table_lookup(app.row_idx_map, select_full_path);
    if (!val) return;
    int row_idx = GPOINTER_TO_INT(val) - 1;
    if (row_idx < 0) return;

    GtkTreePath *tpath = gtk_tree_path_new_from_indices(row_idx, -1);
    if (!tpath) return;

    if (app.view_mode == VIEW_MODE_LIST && app.tree_view && GTK_IS_TREE_VIEW(app.tree_view)) {
        GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(app.tree_view));
        gtk_tree_selection_unselect_all(sel);
        gtk_tree_selection_select_path(sel, tpath);
        gtk_tree_view_set_cursor(GTK_TREE_VIEW(app.tree_view), tpath, NULL, FALSE);
        gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(app.tree_view), tpath, NULL, TRUE, 0.5, 0.0);
        gtk_widget_grab_focus(app.tree_view);
    } else if (app.icon_view && GTK_IS_ICON_VIEW(app.icon_view)) {
        gtk_icon_view_unselect_all(GTK_ICON_VIEW(app.icon_view));
        gtk_icon_view_select_path(GTK_ICON_VIEW(app.icon_view), tpath);
        gtk_icon_view_set_cursor(GTK_ICON_VIEW(app.icon_view), tpath, NULL, FALSE);
        gtk_icon_view_scroll_to_path(GTK_ICON_VIEW(app.icon_view), tpath, TRUE, 0.5, 0.0);
        gtk_widget_grab_focus(app.icon_view);
    }
    gtk_tree_path_free(tpath);
}

static gboolean schedule_visible_thumbs_idle(gpointer data) {
    (void)data;
    if (!app.is_quitting) {
        schedule_visible_thumbnails();
    }
    return G_SOURCE_REMOVE;
}

static void schedule_visible_thumbnails(void) {
    if (app.is_quitting || !app.list_store || !app.thread_pool) return;

    GtkTreeModel *model = GTK_TREE_MODEL(app.list_store);
    int total = gtk_tree_model_iter_n_children(model, NULL);
    if (total <= 0) return;

    int start_idx = 0;
    int end_idx = (total < 60) ? (total - 1) : 59;

    GtkTreePath *start_p = NULL, *end_p = NULL;
    gboolean got_range = FALSE;

    if (app.view_mode == VIEW_MODE_ICONS && app.icon_view && gtk_widget_get_mapped(app.icon_view)) {
        got_range = gtk_icon_view_get_visible_range(GTK_ICON_VIEW(app.icon_view), &start_p, &end_p);
    } else if (app.view_mode == VIEW_MODE_LIST && app.tree_view && gtk_widget_get_mapped(app.tree_view)) {
        got_range = gtk_tree_view_get_visible_range(GTK_TREE_VIEW(app.tree_view), &start_p, &end_p);
    }

    if (got_range && start_p && end_p) {
        int *si = gtk_tree_path_get_indices(start_p);
        int *ei = gtk_tree_path_get_indices(end_p);
        if (si && ei) {
            start_idx = si[0];
            end_idx = ei[0];
        }
    }
    if (start_p) gtk_tree_path_free(start_p);
    if (end_p) gtk_tree_path_free(end_p);

    if (start_idx < 0) start_idx = 0;
    if (end_idx < start_idx) end_idx = start_idx;
    if (end_idx >= total) end_idx = total - 1;
    int list_icon_size = 22;
    int active_size = (app.view_mode == VIEW_MODE_ICONS) ? app.icon_size : list_icon_size;

    pthread_mutex_lock(&app.state_mutex);
    guint gen = app.generation_id;
    app.viewport_start = 0;
    app.viewport_end = total - 1;
    pthread_mutex_unlock(&app.state_mutex);

    if (!app.thumb_queued_set) {
        app.thumb_queued_set = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    }

    if ((int)g_hash_table_size(app.thumb_queued_set) >= total) {
        return;
    }

    int ranges[3][2] = {
        { start_idx, end_idx },
        { end_idx + 1, total - 1 },
        { 0, start_idx - 1 }
    };
    for (int r = 0; r < 3; r++) {
        int r_start = ranges[r][0];
        int r_end = ranges[r][1];
        if (r_start > r_end) continue;

        GtkTreeIter iter;
        GtkTreePath *cur_p = gtk_tree_path_new_from_indices(r_start, -1);
        gboolean valid = gtk_tree_model_get_iter(model, &iter, cur_p);
        gtk_tree_path_free(cur_p);

        for (int idx = r_start; valid && idx <= r_end; idx++) {
            gboolean is_dir = FALSE;
            char *full_path = NULL;
            gtk_tree_model_get(model, &iter, COL_IS_DIR, &is_dir, COL_FULL_PATH, &full_path, -1);

            if (full_path && !is_dir && !g_str_has_prefix(full_path, "trash:///")) {
                if (!g_hash_table_contains(app.thumb_queued_set, full_path)) {
                    g_hash_table_insert(app.thumb_queued_set, g_strdup(full_path), GINT_TO_POINTER(idx + 1));
                    ThumbnailTask *task = g_new0(ThumbnailTask, 1);
                    task->full_path = g_strdup(full_path);
                    task->icon_size = active_size;
                    task->row_idx = idx;
                    task->gen_id = gen;
                    g_thread_pool_push(app.thread_pool, task, NULL);
                }
            }
            g_free(full_path);
            valid = gtk_tree_model_iter_next(model, &iter);
        }
    }
}

static void populate_view_from_entries(void) {
    if (app.is_quitting || !app.list_store) return;

    pthread_mutex_lock(&app.state_mutex);
    app.generation_id++;
    pthread_mutex_unlock(&app.state_mutex);
    g_mutex_lock(&app.ffmpeg_mutex);
    g_cond_broadcast(&app.ffmpeg_cond);
    g_mutex_unlock(&app.ffmpeg_mutex);

    if (app.scroll_thumb_debounce_id > 0) {
        g_source_remove(app.scroll_thumb_debounce_id);
        app.scroll_thumb_debounce_id = 0;
    }

    if (app.row_idx_map) {
        g_hash_table_remove_all(app.row_idx_map);
    } else {
        app.row_idx_map = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    }

    if (app.thumb_queued_set) {
        g_hash_table_remove_all(app.thumb_queued_set);
    }

    if (app.tree_view && GTK_IS_TREE_VIEW(app.tree_view)) {
        gtk_tree_view_set_model(GTK_TREE_VIEW(app.tree_view), NULL);
    }
    if (app.icon_view && GTK_IS_ICON_VIEW(app.icon_view)) {
        gtk_icon_view_set_model(GTK_ICON_VIEW(app.icon_view), NULL);
    }

    gtk_list_store_clear(app.list_store);

    int list_icon_size = 22;
    int active_size = (app.view_mode == VIEW_MODE_ICONS) ? app.icon_size : list_icon_size;
    gboolean filtering = (app.search_query[0] != '\0');

    GtkTreeModel *model = GTK_TREE_MODEL(app.list_store);
    int row_idx = 0;

    if (filtering) {
        BrootQuery bq;
        broot_query_init(&bq, app.search_query);
        GArray *filtered = g_array_new(FALSE, FALSE, sizeof(FilteredEntry));
        for (GList *l = app.current_entries; l != NULL; l = l->next) {
            DirEntryItem *it = l->data;
            int score = broot_fuzzy_score_q(&bq, it->name, NULL, 0, NULL);
            if (score <= 0) continue;
            FilteredEntry fe;
            fe.item = it;
            fe.score = score;
            g_array_append_val(filtered, fe);
        }
        if (filtered->len > 1) {
            g_array_sort(filtered, compare_filtered_entries);
        }
        for (guint i = 0; i < filtered->len; i++, row_idx++) {
            FilteredEntry *fe = &g_array_index(filtered, FilteredEntry, i);
            DirEntryItem *it = fe->item;

            GdkPixbuf *pix = get_cached_icon_by_ext(it->is_dir, it->name, active_size);
            char *sz_str = format_size(it->size, it->is_dir);
            char *safe_utf8 = g_filename_display_name(it->name ? it->name : "");
            int pos[256];
            int cnt = 0;
            broot_fuzzy_score_q(&bq, safe_utf8, pos, 256, &cnt);
            char *disp_markup = build_highlighted_markup(safe_utf8, pos, cnt);
            g_free(safe_utf8);

            GtkTreeIter iter;
            gtk_list_store_insert_with_values(app.list_store, &iter, -1,
                                              COL_PIXBUF, pix,
                                              COL_NAME, it->name,
                                              COL_DISPLAY_NAME, disp_markup,
                                              COL_SIZE, sz_str,
                                              COL_IS_DIR, it->is_dir,
                                              COL_FULL_PATH, it->full_path,
                                              -1);

            if (it->full_path) {
                g_hash_table_insert(app.row_idx_map, g_strdup(it->full_path), GINT_TO_POINTER(row_idx + 1));
            }

            if (pix) g_object_unref(pix);
            g_free(sz_str);
            g_free(disp_markup);
        }
        g_array_free(filtered, TRUE);
    } else {
        for (GList *l = app.current_entries; l != NULL; l = l->next, row_idx++) {
            DirEntryItem *it = l->data;

            GdkPixbuf *pix = get_cached_icon_by_ext(it->is_dir, it->name, active_size);
            char *sz_str = format_size(it->size, it->is_dir);
            char *safe_utf8 = g_filename_display_name(it->name ? it->name : "");
            char *disp_markup = g_markup_escape_text(safe_utf8, -1);
            g_free(safe_utf8);

            GtkTreeIter iter;
            gtk_list_store_insert_with_values(app.list_store, &iter, -1,
                                              COL_PIXBUF, pix,
                                              COL_NAME, it->name,
                                              COL_DISPLAY_NAME, disp_markup,
                                              COL_SIZE, sz_str,
                                              COL_IS_DIR, it->is_dir,
                                              COL_FULL_PATH, it->full_path,
                                              -1);

            if (it->full_path) {
                g_hash_table_insert(app.row_idx_map, g_strdup(it->full_path), GINT_TO_POINTER(row_idx + 1));
            }

            if (pix) g_object_unref(pix);
            g_free(sz_str);
            g_free(disp_markup);
        }
    }

    if (app.view_mode == VIEW_MODE_LIST) {
        if (app.tree_view && GTK_IS_TREE_VIEW(app.tree_view)) {
            gtk_tree_view_set_model(GTK_TREE_VIEW(app.tree_view), model);
        }
    } else {
        if (app.icon_view && GTK_IS_ICON_VIEW(app.icon_view)) {
            gtk_icon_view_set_model(GTK_ICON_VIEW(app.icon_view), model);
        }
    }

    if (filtering) {
        GtkTreeIter first;
        if (gtk_tree_model_get_iter_first(model, &first)) {
            GtkTreePath *best_path = gtk_tree_model_get_path(model, &first);
            if (app.view_mode == VIEW_MODE_LIST && app.tree_view && GTK_IS_TREE_VIEW(app.tree_view)) {
                GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(app.tree_view));
                gtk_tree_selection_unselect_all(sel);
                gtk_tree_selection_select_path(sel, best_path);
                gtk_tree_view_set_cursor(GTK_TREE_VIEW(app.tree_view), best_path, NULL, FALSE);
                gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(app.tree_view), best_path, NULL, FALSE, 0, 0);
            } else if (app.icon_view && GTK_IS_ICON_VIEW(app.icon_view)) {
                gtk_icon_view_unselect_all(GTK_ICON_VIEW(app.icon_view));
                gtk_icon_view_select_path(GTK_ICON_VIEW(app.icon_view), best_path);
                gtk_icon_view_set_cursor(GTK_ICON_VIEW(app.icon_view), best_path, NULL, FALSE);
                gtk_icon_view_scroll_to_path(GTK_ICON_VIEW(app.icon_view), best_path, FALSE, 0, 0);
            }
            gtk_tree_path_free(best_path);
        }
    }

    update_status_bar_info();
    g_idle_add(schedule_visible_thumbs_idle, NULL);
}

static char *get_orig_path_from_trash_info(const char *trash_file_path);

typedef struct {
    char *target_dir;
    gboolean show_hidden;
    SortMode sort_mode;
    guint gen_id;
    GCancellable *cancellable;
    GList *items;
    char *error_msg;
} DirLoadTask;

static int compare_dir_entries_with_mode(gconstpointer a, gconstpointer b, gpointer user_data) {
    SortMode mode = (SortMode)GPOINTER_TO_INT(user_data);
    const DirEntryItem *ea = a;
    const DirEntryItem *eb = b;

    if (ea->is_dir != eb->is_dir) {
        return ea->is_dir ? -1 : 1;
    }

    int cmp = (ea->sort_key && eb->sort_key)
        ? strcmp(ea->sort_key, eb->sort_key)
        : g_utf8_collate(ea->name, eb->name);
    switch (mode) {
        case SORT_NAME_DESC:
            return -cmp;
        case SORT_SIZE:
            if (ea->size != eb->size) return (ea->size > eb->size) ? -1 : 1;
            return cmp;
        case SORT_TIME:
            if (ea->mtime != eb->mtime) return (ea->mtime > eb->mtime) ? -1 : 1;
            return cmp;
        case SORT_NAME_ASC:
        default:
            return cmp;
    }
}

static void cancel_dir_load(void) {
    app.dir_load_gen++;
    if (app.dir_load_cancellable) {
        g_cancellable_cancel(app.dir_load_cancellable);
        g_object_unref(app.dir_load_cancellable);
        app.dir_load_cancellable = NULL;
    }
}

static gboolean apply_dir_load_idle(gpointer data) {
    DirLoadTask *task = data;
    if (!app.is_quitting &&
        !g_cancellable_is_cancelled(task->cancellable) &&
        task->gen_id == app.dir_load_gen &&
        app.list_store) {

        if (task->error_msg) {
            set_status("Cannot open directory: %s", task->error_msg);
            g_list_free_full(app.current_entries, free_dir_entry_item);
            app.current_entries = NULL;
            if (app.entry_map) g_hash_table_remove_all(app.entry_map);
            gtk_list_store_clear(app.list_store);
            update_status_bar_info();
        } else {
            g_list_free_full(app.current_entries, free_dir_entry_item);
            app.current_entries = task->items;
            task->items = NULL;

            if (!app.entry_map) {
                app.entry_map = g_hash_table_new(g_str_hash, g_str_equal);
            } else {
                g_hash_table_remove_all(app.entry_map);
            }
            for (GList *l = app.current_entries; l != NULL; l = l->next) {
                DirEntryItem *it = l->data;
                if (it->full_path) {
                    g_hash_table_insert(app.entry_map, it->full_path, it);
                }
            }

            setup_dir_monitor(task->target_dir);
            populate_view_from_entries();

            if (app.pending_select_path) {
                select_path_in_current_view(app.pending_select_path);
                g_clear_pointer(&app.pending_select_path, g_free);
            }
        }
    }

    if (task->items) g_list_free_full(task->items, free_dir_entry_item);
    g_free(task->error_msg);
    g_free(task->target_dir);
    g_object_unref(task->cancellable);
    g_free(task);
    return G_SOURCE_REMOVE;
}

static gpointer dir_load_worker_thread(gpointer data) {
    DirLoadTask *task = data;
    GList *items = NULL;

    if (g_str_has_prefix(task->target_dir, "trash:///")) {
        GFile *trash_root = g_file_new_for_uri("trash:///");
        GError *gio_err = NULL;
        GFileEnumerator *en = g_file_enumerate_children(
            trash_root,
            G_FILE_ATTRIBUTE_STANDARD_NAME ","
            G_FILE_ATTRIBUTE_STANDARD_DISPLAY_NAME ","
            G_FILE_ATTRIBUTE_STANDARD_TYPE ","
            G_FILE_ATTRIBUTE_STANDARD_SIZE ","
            G_FILE_ATTRIBUTE_TIME_MODIFIED ","
            G_FILE_ATTRIBUTE_TRASH_ORIG_PATH ","
            G_FILE_ATTRIBUTE_TRASH_DELETION_DATE,
            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
            task->cancellable, &gio_err
        );

        if (en) {
            GFileInfo *info;
            while (!g_cancellable_is_cancelled(task->cancellable) &&
                   (info = g_file_enumerator_next_file(en, task->cancellable, NULL)) != NULL) {
                const char *ename = g_file_info_get_name(info);
                const char *dname = g_file_info_get_display_name(info);
                const char *orig_bstr = g_file_info_get_attribute_byte_string(info, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH);
                GFile *child = g_file_get_child(trash_root, ename);
                char *uri = g_file_get_uri(child);

                DirEntryItem *it = g_new0(DirEntryItem, 1);
                it->name = g_strdup(dname ? dname : ename);
                it->full_path = uri;
                it->orig_path = orig_bstr ? g_strdup(orig_bstr) : NULL;
                it->is_dir = (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY);
                it->size = g_file_info_get_size(info);
                it->mtime = (gint64)g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_MODIFIED);

                GDateTime *dt = g_file_info_get_deletion_date(info);
                if (dt) {
                    it->deletion_date = g_date_time_format(dt, "%Y-%m-%d %H:%M:%S");
                    g_date_time_unref(dt);
                }

                items = g_list_prepend(items, it);
                g_object_unref(child);
                g_object_unref(info);
            }
            g_object_unref(en);
        } else if (!g_cancellable_is_cancelled(task->cancellable)) {
            if (gio_err) g_error_free(gio_err);

            char *trash_files = get_local_trash_files_dir();
            DIR *dir = opendir(trash_files);
            if (dir) {
                int dfd = dirfd(dir);
                struct dirent *ent;
                while (!g_cancellable_is_cancelled(task->cancellable) && (ent = readdir(dir)) != NULL) {
                    const char *name = ent->d_name;
                    if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) continue;
                    char *full_path = g_build_filename(trash_files, name, NULL);
                    struct stat st;
                    gboolean is_dir = FALSE;
                    goffset sz = 0;
                    gint64 mtime = 0;
                    if (fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
                        is_dir = S_ISDIR(st.st_mode);
                        sz = st.st_size;
                        mtime = st.st_mtime;
                    }
                    DirEntryItem *it = g_new0(DirEntryItem, 1);
                    it->name = g_strdup(name);
                    it->full_path = full_path;
                    it->orig_path = get_orig_path_from_trash_info(full_path);
                    it->size = sz;
                    it->mtime = mtime;
                    it->is_dir = is_dir;
                    items = g_list_prepend(items, it);
                }
                closedir(dir);
            }
            g_free(trash_files);
        } else {
            if (gio_err) g_error_free(gio_err);
        }
        g_object_unref(trash_root);
    } else {
        DIR *dir = opendir(task->target_dir);
        if (!dir) {
            task->error_msg = g_strdup(strerror(errno));
        } else {
            int dfd = dirfd(dir);
            struct dirent *ent;
            guint count = 0;
            while ((ent = readdir(dir)) != NULL) {
                if ((++count & 255) == 0 && g_cancellable_is_cancelled(task->cancellable)) {
                    break;
                }
                const char *name = ent->d_name;
                if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) continue;
                if (!task->show_hidden && name[0] == '.') continue;

                struct stat st;
                gboolean is_dir = FALSE;
                goffset sz = 0;
                gint64 mtime = 0;
                if (fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
                    if (S_ISLNK(st.st_mode)) {
                        struct stat tst;
                        if (fstatat(dfd, name, &tst, 0) == 0) {
                            st = tst;
                        }
                    }
                    is_dir = S_ISDIR(st.st_mode);
                    sz = st.st_size;
                    mtime = st.st_mtime;
                }
                DirEntryItem *it = g_new0(DirEntryItem, 1);
                it->name = g_strdup(name);
                it->sort_key = g_utf8_collate_key_for_filename(name, -1);
                it->full_path = g_build_filename(task->target_dir, name, NULL);
                it->size = sz;
                it->mtime = mtime;
                it->is_dir = is_dir;
                items = g_list_prepend(items, it);
            }
            closedir(dir);
        }
    }

    if (!g_cancellable_is_cancelled(task->cancellable) && !task->error_msg && items) {
        items = g_list_sort_with_data(items, compare_dir_entries_with_mode, GINT_TO_POINTER((int)task->sort_mode));
    }
    task->items = items;

    g_idle_add(apply_dir_load_idle, task);
    return NULL;
}

static void refresh_dir(void) {
    if (app.is_quitting || !app.current_dir || !app.list_store) return;

    cancel_dir_load();
    setup_dir_monitor(NULL);
    app.dir_load_cancellable = g_cancellable_new();

    set_status("Loading: %s...", app.current_dir);

    DirLoadTask *task = g_new0(DirLoadTask, 1);
    task->target_dir = g_strdup(app.current_dir);
    task->show_hidden = app.show_hidden;
    task->sort_mode = app.sort_mode;
    task->gen_id = app.dir_load_gen;
    task->cancellable = g_object_ref(app.dir_load_cancellable);

    GThread *t = g_thread_new("dir-loader", dir_load_worker_thread, task);
    if (t) g_thread_unref(t);
}

static char *expand_tilde_path(const char *raw_path) {
    if (!raw_path || !*raw_path) return NULL;
    if (g_strcmp0(raw_path, "~") == 0) {
        return g_strdup(g_get_home_dir());
    }
    if (g_str_has_prefix(raw_path, "~/")) {
        return g_build_filename(g_get_home_dir(), raw_path + 2, NULL);
    }
    return g_strdup(raw_path);
}

static void navigate_to(const char *path, gboolean record_history) {
    if (!path || !*path) return;

    char *resolved = NULL;
    if (g_strcmp0(path, "trash:///") == 0 || g_strcmp0(path, "trash:") == 0) {
        resolved = g_strdup("trash:///");
    } else {
        char *expanded = expand_tilde_path(path);
        const char *base = (app.current_dir && !is_in_trash()) ? app.current_dir : "/";
        resolved = g_canonicalize_filename(expanded, base);
        g_free(expanded);
    }

    if (app.current_dir && g_strcmp0(app.current_dir, resolved) == 0) {
        if (app.path_entry && GTK_IS_ENTRY(app.path_entry)) {
            gtk_entry_set_text(GTK_ENTRY(app.path_entry), resolved);
        }
        g_free(resolved);
        refresh_dir();
        return;
    }

    if (record_history && app.current_dir) {
        app.history_back = g_list_prepend(app.history_back, g_strdup(app.current_dir));
        free_string_list(&app.history_fwd);
    }

    g_free(app.current_dir);
    app.current_dir = resolved;
    app.search_query[0] = '\0';

    if (app.path_entry && GTK_IS_ENTRY(app.path_entry)) {
        gtk_entry_set_text(GTK_ENTRY(app.path_entry), app.current_dir);
    }

    refresh_dir();
}

static void navigate_and_select(const char *dir_path, const char *select_full_path) {
    g_free(app.pending_select_path);
    app.pending_select_path = select_full_path ? g_strdup(select_full_path) : NULL;
    navigate_to(dir_path, TRUE);
}

static void go_back(void) {
    if (!app.history_back) return;
    char *prev = app.history_back->data;
    app.history_back = g_list_delete_link(app.history_back, app.history_back);

    if (app.current_dir) {
        app.history_fwd = g_list_prepend(app.history_fwd, g_strdup(app.current_dir));
    }

    navigate_to(prev, FALSE);
    g_free(prev);
}

static void go_forward(void) {
    if (!app.history_fwd) return;
    char *next = app.history_fwd->data;
    app.history_fwd = g_list_delete_link(app.history_fwd, app.history_fwd);

    if (app.current_dir) {
        app.history_back = g_list_prepend(app.history_back, g_strdup(app.current_dir));
    }

    navigate_to(next, FALSE);
    g_free(next);
}

static void on_child_exited(GPid pid, gint wait_status, gpointer user_data) {
    char *label = user_data;
    g_spawn_close_pid(pid);

    if (WIFEXITED(wait_status)) {
        int code = WEXITSTATUS(wait_status);
        if (code != 0) {
            set_status("Exited (%d): %s", code, label ? label : "");
        }
    } else if (WIFSIGNALED(wait_status)) {
        set_status("Killed by signal %d: %s", WTERMSIG(wait_status), label ? label : "");
    }

    g_free(label);
}

static gboolean has_executable_flag(const char *path) {
    struct stat st;
    if (!path || stat(path, &st) != 0) return FALSE;
    if (!S_ISREG(st.st_mode)) return FALSE;
    return access(path, X_OK) == 0;
}

static gboolean looks_like_executable_binary_or_script(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return FALSE;

    unsigned char hdr[4] = {0};
    size_t n = fread(hdr, 1, sizeof(hdr), fp);
    fclose(fp);

    if (n >= 2 && hdr[0] == '#' && hdr[1] == '!') {
        return TRUE;
    }
    if (n == 4 && hdr[0] == 0x7f && hdr[1] == 'E' && hdr[2] == 'L' && hdr[3] == 'F') {
        return TRUE;
    }
    return FALSE;
}

static void open_file_or_binary(const char *path) {
    if (!path) return;
    if (is_in_trash() && (g_str_has_prefix(path, "trash:///") || g_str_has_prefix(path, g_get_user_data_dir()))) {
        open_file_properties_dialog(path);
        return;
    }

    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
        navigate_to(path, TRUE);
        return;
    }

    if (has_executable_flag(path) && looks_like_executable_binary_or_script(path)) {
        char *argv[] = { (char *)path, NULL };
        GError *err = NULL;
        GPid pid = 0;
        const char *work_dir = (app.current_dir && !is_in_trash()) ? app.current_dir : NULL;

        char **envp = g_get_environ();
        char *bin_dir = g_path_get_dirname(path);
        const char *cur_ld = g_environ_getenv(envp, "LD_LIBRARY_PATH");
        char *new_ld = NULL;

        if (bin_dir && *bin_dir) {
            if (cur_ld && *cur_ld) {
                new_ld = g_strdup_printf("%s:%s", bin_dir, cur_ld);
            } else {
                new_ld = g_strdup(bin_dir);
            }
            envp = g_environ_setenv(envp, "LD_LIBRARY_PATH", new_ld, TRUE);
        }

        if (g_spawn_async(work_dir, argv, envp, G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &pid, &err)) {
            char *base = g_path_get_basename(path);
            set_status("Launched executable: %s", base ? base : path);
            g_child_watch_add(pid, on_child_exited, g_strdup(base ? base : path));
            g_free(base);
        } else {
            set_status("Executable launch failed: %s", err ? err->message : "unknown error");
            if (err) g_error_free(err);
        }

        g_free(new_ld);
        g_free(bin_dir);
        g_strfreev(envp);
        return;
    }

    const char *work_dir = (app.current_dir && !is_in_trash()) ? app.current_dir : NULL;
    GError *app_err = NULL;
    gboolean launched = FALSE;

    GFile *file = g_file_new_for_path(path);
    if (file) {
        GAppInfo *handler = g_file_query_default_handler(file, NULL, &app_err);
        if (handler) {
            GList files_list = { .data = file, .next = NULL, .prev = NULL };
            g_clear_error(&app_err);
            launched = g_app_info_launch(handler, &files_list, NULL, &app_err);
            g_object_unref(handler);
        }
        g_object_unref(file);
    }

    if (!launched) {
        char *uri = g_filename_to_uri(path, NULL, NULL);
        if (uri) {
            g_clear_error(&app_err);
            launched = g_app_info_launch_default_for_uri(uri, NULL, &app_err);
            g_free(uri);
        }
    }

    if (!launched) {
        char *xdg_argv[] = { "xdg-open", (char *)path, NULL };
        GError *xdg_err = NULL;
        if (g_spawn_async(work_dir, xdg_argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &xdg_err)) {
            set_status("Opened via xdg-open: %s", path);
            g_clear_error(&app_err);
            return;
        }
        if (xdg_err) g_error_free(xdg_err);

        char *argv[] = { app.terminal_cmd ? app.terminal_cmd : "l-term", "-e", "nvim", "--", (char *)path, NULL };
        GError *term_err = NULL;

        if (g_spawn_async(work_dir, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &term_err)) {
            set_status("Opened in editor: %s", path);
        } else {
            set_status("Open error: %s", app_err ? app_err->message : "no handler");
            if (term_err) g_error_free(term_err);
        }
    }
    g_clear_error(&app_err);
}

static void open_currently_selected(void) {
    GList *sel = get_selected_paths();
    if (!sel || !sel->data) {
        free_string_list(&sel);
        return;
    }
    open_file_or_binary((const char *)sel->data);
    free_string_list(&sel);
}

static void set_status(const char *fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (app.status_label && GTK_IS_LABEL(app.status_label)) {
        gtk_label_set_text(GTK_LABEL(app.status_label), buf);
    }
}

static void set_status_markup(const char *fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (app.status_label && GTK_IS_LABEL(app.status_label)) {
        gtk_label_set_markup(GTK_LABEL(app.status_label), buf);
    }
}

static void free_string_list(GList **list) {
    if (!list || !*list) return;
    g_list_free_full(*list, g_free);
    *list = NULL;
}

static GdkPixbuf *load_safe_icon(const char *icon_name, int size) {
    if (!icon_name || !*icon_name) return NULL;

    char key_buf[160];
    snprintf(key_buf, sizeof(key_buf), "%s:%d", icon_name, size);

    pthread_mutex_lock(&app.state_mutex);
    if (app.icon_cache) {
        gpointer orig_key = NULL;
        gpointer cached = NULL;
        if (g_hash_table_lookup_extended(app.icon_cache, key_buf, &orig_key, &cached)) {
            if (cached) g_object_ref(cached);
            pthread_mutex_unlock(&app.state_mutex);
            return (GdkPixbuf *)cached;
        }
    }
    pthread_mutex_unlock(&app.state_mutex);

    GtkIconTheme *theme = gtk_icon_theme_get_default();
    if (!theme) return NULL;

    GError *error = NULL;
    GdkPixbuf *pix = gtk_icon_theme_load_icon(theme, icon_name, size, GTK_ICON_LOOKUP_FORCE_SIZE, &error);
    if (error) {
        g_error_free(error);
        pix = NULL;
    }

    pthread_mutex_lock(&app.state_mutex);
    if (!app.icon_cache) {
        app.icon_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    }
    if (pix) {
        g_hash_table_insert(app.icon_cache, g_strdup(key_buf), g_object_ref(pix));
    } else {
        g_hash_table_insert(app.icon_cache, g_strdup(key_buf), NULL);
    }
    pthread_mutex_unlock(&app.state_mutex);
    return pix;
}

static GdkPixbuf *load_first_available_icon(const char * const *names, int count, int size) {
    for (int i = 0; i < count; i++) {
        GdkPixbuf *pix = load_safe_icon(names[i], size);
        if (pix) return pix;
    }
    return NULL;
}

static GdkPixbuf *get_cached_icon_by_ext(gboolean is_dir, const char *name, int size) {
    if (is_dir) {
        static const char * const dir_icons[] = {"folder", "inode-directory"};
        return load_first_available_icon(dir_icons, 2, size);
    }
    static const char * const fallback_icons[] = {"text-x-generic"};
    static const char * const img_icons[] = {"image-x-generic"};
    static const char * const svg_icons[] = {"image-svg+xml", "image-x-generic"};
    static const char * const audio_icons[] = {"audio-x-generic"};
    static const char * const video_icons[] = {"video-x-generic"};
    static const char * const archive_icons[] = {"package-x-generic", "application-x-archive"};
    static const char * const iso_icons[] = {"application-x-cd-image", "media-optical", "drive-optical", "package-x-generic"};
    static const char * const pkg_icons[] = {"application-x-executable", "package-x-generic"};
    static const char * const appimage_icons[] = {"application-vnd.appimage", "application-x-executable", "package-x-generic"};
    static const char * const db_icons[] = {"application-vnd.sqlite3", "server-database", "x-office-spreadsheet"};
    static const char * const torrent_icons[] = {"application-x-bittorrent", "package-x-generic"};
    static const char * const font_icons[] = {"font-x-generic", "application-x-font-ttf"};
    static const char * const pdf_icons[] = {"application-pdf", "x-office-document"};
    static const char * const doc_icons[] = {"x-office-document", "application-msword"};
    static const char * const sheet_icons[] = {"x-office-spreadsheet"};
    static const char * const pres_icons[] = {"x-office-presentation"};
    static const char * const cert_icons[] = {"application-certificate", "security-high", "text-x-generic"};
    static const char * const cad_icons[] = {"application-x-blender", "image-x-generic"};
    static const char * const csrc_icons[] = {"text-x-csrc", "text-x-script"};
    static const char * const cppsrc_icons[] = {"text-x-c++src", "text-x-csrc", "text-x-script"};
    static const char * const script_icons[] = {"text-x-script", "text-x-generic"};
    static const char * const html_icons[] = {"text-html", "text-x-script", "text-x-generic"};
    static const char * const json_icons[] = {"application-json", "text-x-script", "text-x-generic"};
    static const char * const md_icons[] = {"text-x-markdown", "text-x-generic"};

    if (name) {
        const char *ext = strrchr(name, '.');
        if (g_ascii_strcasecmp(name, "Makefile") == 0 ||
            g_ascii_strcasecmp(name, "CMakeLists.txt") == 0 ||
            g_ascii_strcasecmp(name, "Dockerfile") == 0 ||
            g_ascii_strcasecmp(name, "meson.build") == 0) {
            GdkPixbuf *p = load_first_available_icon(script_icons, 2, size);
            if (p) return p;
        } else if (ext) {
            if (g_ascii_strcasecmp(ext, ".iso") == 0 || g_ascii_strcasecmp(ext, ".img") == 0 ||
                g_ascii_strcasecmp(ext, ".dmg") == 0 || g_ascii_strcasecmp(ext, ".qcow2") == 0 ||
                g_ascii_strcasecmp(ext, ".vdi") == 0 || g_ascii_strcasecmp(ext, ".vmdk") == 0 ||
                g_ascii_strcasecmp(ext, ".vhd") == 0 || g_ascii_strcasecmp(ext, ".nrg") == 0 ||
                g_ascii_strcasecmp(ext, ".cue") == 0) {
                GdkPixbuf *p = load_first_available_icon(iso_icons, 4, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".svg") == 0) {
                GdkPixbuf *p = load_first_available_icon(svg_icons, 2, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".png") == 0 || g_ascii_strcasecmp(ext, ".jpg") == 0 ||
                       g_ascii_strcasecmp(ext, ".jpeg") == 0 || g_ascii_strcasecmp(ext, ".gif") == 0 ||
                       g_ascii_strcasecmp(ext, ".webp") == 0 || g_ascii_strcasecmp(ext, ".bmp") == 0 ||
                       g_ascii_strcasecmp(ext, ".ico") == 0 || g_ascii_strcasecmp(ext, ".tiff") == 0 ||
                       g_ascii_strcasecmp(ext, ".tif") == 0 || g_ascii_strcasecmp(ext, ".avif") == 0 ||
                       g_ascii_strcasecmp(ext, ".heic") == 0 || g_ascii_strcasecmp(ext, ".jxl") == 0 ||
                       g_ascii_strcasecmp(ext, ".psd") == 0 || g_ascii_strcasecmp(ext, ".xcf") == 0 ||
                       g_ascii_strcasecmp(ext, ".kra") == 0 || g_ascii_strcasecmp(ext, ".eps") == 0 ||
                       g_ascii_strcasecmp(ext, ".ai") == 0) {
                GdkPixbuf *p = load_first_available_icon(img_icons, 1, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".mp3") == 0 || g_ascii_strcasecmp(ext, ".flac") == 0 ||
                       g_ascii_strcasecmp(ext, ".wav") == 0 || g_ascii_strcasecmp(ext, ".ogg") == 0 ||
                       g_ascii_strcasecmp(ext, ".opus") == 0 || g_ascii_strcasecmp(ext, ".m4a") == 0 ||
                       g_ascii_strcasecmp(ext, ".aac") == 0 || g_ascii_strcasecmp(ext, ".wma") == 0 ||
                       g_ascii_strcasecmp(ext, ".aiff") == 0 || g_ascii_strcasecmp(ext, ".mid") == 0 ||
                       g_ascii_strcasecmp(ext, ".midi") == 0 || g_ascii_strcasecmp(ext, ".m3u") == 0 ||
                       g_ascii_strcasecmp(ext, ".m3u8") == 0 || g_ascii_strcasecmp(ext, ".pls") == 0) {
                GdkPixbuf *p = load_first_available_icon(audio_icons, 1, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".mp4") == 0 || g_ascii_strcasecmp(ext, ".mkv") == 0 ||
                       g_ascii_strcasecmp(ext, ".avi") == 0 || g_ascii_strcasecmp(ext, ".mov") == 0 ||
                       g_ascii_strcasecmp(ext, ".webm") == 0 || g_ascii_strcasecmp(ext, ".wmv") == 0 ||
                       g_ascii_strcasecmp(ext, ".flv") == 0 || g_ascii_strcasecmp(ext, ".m4v") == 0 ||
                       g_ascii_strcasecmp(ext, ".mpg") == 0 || g_ascii_strcasecmp(ext, ".mpeg") == 0 ||
                       g_ascii_strcasecmp(ext, ".3gp") == 0) {
                GdkPixbuf *p = load_first_available_icon(video_icons, 1, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".zip") == 0 || g_ascii_strcasecmp(ext, ".tar") == 0 ||
                       g_ascii_strcasecmp(ext, ".gz") == 0 || g_ascii_strcasecmp(ext, ".tgz") == 0 ||
                       g_ascii_strcasecmp(ext, ".bz2") == 0 || g_ascii_strcasecmp(ext, ".tbz2") == 0 ||
                       g_ascii_strcasecmp(ext, ".xz") == 0 || g_ascii_strcasecmp(ext, ".txz") == 0 ||
                       g_ascii_strcasecmp(ext, ".zst") == 0 || g_ascii_strcasecmp(ext, ".lz4") == 0 ||
                       g_ascii_strcasecmp(ext, ".lzma") == 0 || g_ascii_strcasecmp(ext, ".7z") == 0 ||
                       g_ascii_strcasecmp(ext, ".rar") == 0 || g_ascii_strcasecmp(ext, ".cab") == 0 ||
                       g_ascii_strcasecmp(ext, ".cpio") == 0) {
                GdkPixbuf *p = load_first_available_icon(archive_icons, 2, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".appimage") == 0) {
                GdkPixbuf *p = load_first_available_icon(appimage_icons, 3, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".deb") == 0 || g_ascii_strcasecmp(ext, ".rpm") == 0 ||
                       g_ascii_strcasecmp(ext, ".flatpak") == 0 || g_ascii_strcasecmp(ext, ".flatpakref") == 0 ||
                       g_ascii_strcasecmp(ext, ".snap") == 0 || g_ascii_strcasecmp(ext, ".apk") == 0 ||
                       g_ascii_strcasecmp(ext, ".exe") == 0 || g_ascii_strcasecmp(ext, ".msi") == 0 ||
                       g_ascii_strcasecmp(ext, ".pkg") == 0 || g_ascii_strcasecmp(ext, ".bin") == 0 ||
                       g_ascii_strcasecmp(ext, ".wasm") == 0) {
                GdkPixbuf *p = load_first_available_icon(pkg_icons, 2, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".db") == 0 || g_ascii_strcasecmp(ext, ".sqlite") == 0 ||
                       g_ascii_strcasecmp(ext, ".sqlite3") == 0 || g_ascii_strcasecmp(ext, ".sql") == 0 ||
                       g_ascii_strcasecmp(ext, ".mdb") == 0) {
                GdkPixbuf *p = load_first_available_icon(db_icons, 3, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".torrent") == 0) {
                GdkPixbuf *p = load_first_available_icon(torrent_icons, 2, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".ttf") == 0 || g_ascii_strcasecmp(ext, ".otf") == 0 ||
                       g_ascii_strcasecmp(ext, ".woff") == 0 || g_ascii_strcasecmp(ext, ".woff2") == 0 ||
                       g_ascii_strcasecmp(ext, ".bdf") == 0 || g_ascii_strcasecmp(ext, ".pcf") == 0) {
                GdkPixbuf *p = load_first_available_icon(font_icons, 2, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".pdf") == 0) {
                GdkPixbuf *p = load_first_available_icon(pdf_icons, 2, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".epub") == 0 || g_ascii_strcasecmp(ext, ".mobi") == 0 ||
                       g_ascii_strcasecmp(ext, ".fb2") == 0 || g_ascii_strcasecmp(ext, ".djvu") == 0 ||
                       g_ascii_strcasecmp(ext, ".cbr") == 0 || g_ascii_strcasecmp(ext, ".cbz") == 0 ||
                       g_ascii_strcasecmp(ext, ".doc") == 0 || g_ascii_strcasecmp(ext, ".docx") == 0 ||
                       g_ascii_strcasecmp(ext, ".odt") == 0 || g_ascii_strcasecmp(ext, ".rtf") == 0) {
                GdkPixbuf *p = load_first_available_icon(doc_icons, 2, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".xls") == 0 || g_ascii_strcasecmp(ext, ".xlsx") == 0 ||
                       g_ascii_strcasecmp(ext, ".ods") == 0 || g_ascii_strcasecmp(ext, ".csv") == 0 ||
                       g_ascii_strcasecmp(ext, ".tsv") == 0) {
                GdkPixbuf *p = load_first_available_icon(sheet_icons, 1, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".ppt") == 0 || g_ascii_strcasecmp(ext, ".pptx") == 0 ||
                       g_ascii_strcasecmp(ext, ".odp") == 0) {
                GdkPixbuf *p = load_first_available_icon(pres_icons, 1, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".pem") == 0 || g_ascii_strcasecmp(ext, ".crt") == 0 ||
                       g_ascii_strcasecmp(ext, ".cer") == 0 || g_ascii_strcasecmp(ext, ".der") == 0 ||
                       g_ascii_strcasecmp(ext, ".key") == 0 || g_ascii_strcasecmp(ext, ".pub") == 0 ||
                       g_ascii_strcasecmp(ext, ".gpg") == 0 || g_ascii_strcasecmp(ext, ".asc") == 0 ||
                       g_ascii_strcasecmp(ext, ".p12") == 0 || g_ascii_strcasecmp(ext, ".pfx") == 0) {
                GdkPixbuf *p = load_first_available_icon(cert_icons, 3, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".blend") == 0 || g_ascii_strcasecmp(ext, ".obj") == 0 ||
                       g_ascii_strcasecmp(ext, ".stl") == 0 || g_ascii_strcasecmp(ext, ".fbx") == 0 ||
                       g_ascii_strcasecmp(ext, ".gltf") == 0 || g_ascii_strcasecmp(ext, ".glb") == 0 ||
                       g_ascii_strcasecmp(ext, ".dae") == 0 || g_ascii_strcasecmp(ext, ".gcode") == 0) {
                GdkPixbuf *p = load_first_available_icon(cad_icons, 2, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".c") == 0 || g_ascii_strcasecmp(ext, ".h") == 0) {
                GdkPixbuf *p = load_first_available_icon(csrc_icons, 2, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".cpp") == 0 || g_ascii_strcasecmp(ext, ".cc") == 0 ||
                       g_ascii_strcasecmp(ext, ".cxx") == 0 || g_ascii_strcasecmp(ext, ".hpp") == 0) {
                GdkPixbuf *p = load_first_available_icon(cppsrc_icons, 3, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".html") == 0 || g_ascii_strcasecmp(ext, ".htm") == 0) {
                GdkPixbuf *p = load_first_available_icon(html_icons, 3, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".json") == 0) {
                GdkPixbuf *p = load_first_available_icon(json_icons, 3, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".md") == 0 || g_ascii_strcasecmp(ext, ".org") == 0) {
                GdkPixbuf *p = load_first_available_icon(md_icons, 2, size);
                if (p) return p;
            } else if (g_ascii_strcasecmp(ext, ".py") == 0 || g_ascii_strcasecmp(ext, ".sh") == 0 ||
                       g_ascii_strcasecmp(ext, ".bash") == 0 || g_ascii_strcasecmp(ext, ".zsh") == 0 ||
                       g_ascii_strcasecmp(ext, ".fish") == 0 || g_ascii_strcasecmp(ext, ".lua") == 0 ||
                       g_ascii_strcasecmp(ext, ".pl") == 0 || g_ascii_strcasecmp(ext, ".rb") == 0 ||
                       g_ascii_strcasecmp(ext, ".js") == 0 || g_ascii_strcasecmp(ext, ".ts") == 0 ||
                       g_ascii_strcasecmp(ext, ".jsx") == 0 || g_ascii_strcasecmp(ext, ".tsx") == 0 ||
                       g_ascii_strcasecmp(ext, ".rs") == 0 || g_ascii_strcasecmp(ext, ".go") == 0 ||
                       g_ascii_strcasecmp(ext, ".java") == 0 || g_ascii_strcasecmp(ext, ".kt") == 0 ||
                       g_ascii_strcasecmp(ext, ".zig") == 0 || g_ascii_strcasecmp(ext, ".nim") == 0 ||
                       g_ascii_strcasecmp(ext, ".css") == 0 || g_ascii_strcasecmp(ext, ".scss") == 0 ||
                       g_ascii_strcasecmp(ext, ".toml") == 0 || g_ascii_strcasecmp(ext, ".yaml") == 0 ||
                       g_ascii_strcasecmp(ext, ".yml") == 0 || g_ascii_strcasecmp(ext, ".xml") == 0 ||
                       g_ascii_strcasecmp(ext, ".ini") == 0 || g_ascii_strcasecmp(ext, ".conf") == 0 ||
                       g_ascii_strcasecmp(ext, ".cfg") == 0 || g_ascii_strcasecmp(ext, ".nix") == 0 ||
                       g_ascii_strcasecmp(ext, ".patch") == 0 || g_ascii_strcasecmp(ext, ".diff") == 0 ||
                       g_ascii_strcasecmp(ext, ".tex") == 0) {
                GdkPixbuf *p = load_first_available_icon(script_icons, 2, size);
                if (p) return p;
            }
        }
    }
    return load_first_available_icon(fallback_icons, 1, size);
}

static gboolean acquire_ffmpeg_slot(guint gen_id) {
    gboolean acquired = FALSE;
    g_mutex_lock(&app.ffmpeg_mutex);
    while (TRUE) {
        pthread_mutex_lock(&app.state_mutex);
        gboolean cancelled = app.is_quitting || (gen_id != app.generation_id);
        pthread_mutex_unlock(&app.state_mutex);
        if (cancelled) {
            break;
        }
        if (app.active_ffmpeg_count < app.max_ffmpeg_count) {
            app.active_ffmpeg_count++;
            acquired = TRUE;
            break;
        }
        gint64 end_time = g_get_monotonic_time() + 50000;
        g_cond_wait_until(&app.ffmpeg_cond, &app.ffmpeg_mutex, end_time);
    }
    g_mutex_unlock(&app.ffmpeg_mutex);
    return acquired;
}

static void release_ffmpeg_slot(void) {
    g_mutex_lock(&app.ffmpeg_mutex);
    if (app.active_ffmpeg_count > 0) {
        app.active_ffmpeg_count--;
    }
    g_cond_signal(&app.ffmpeg_cond);
    g_mutex_unlock(&app.ffmpeg_mutex);
}

static GdkPixbuf *get_heavy_thumbnail(const char *full_path, int size, guint gen_id) {
    if (!full_path || g_str_has_prefix(full_path, "trash:///")) return NULL;
    GdkPixbuf *pix = NULL;
    char *resolved_path = realpath(full_path, NULL);
    const char *cache_target = resolved_path ? resolved_path : full_path;
    char *uri = g_filename_to_uri(cache_target, NULL, NULL);
    if (!uri) {
        free(resolved_path);
        return NULL;
    }

    GChecksum *checksum = g_checksum_new(G_CHECKSUM_MD5);
    if (!checksum) {
        g_free(uri);
        return NULL;
    }

    g_checksum_update(checksum, (const guchar *)uri, strlen(uri));
    const char *hash = g_checksum_get_string(checksum);
    if (!hash) {
        g_checksum_free(checksum);
        g_free(uri);
        return NULL;
    }

    char *hash_filename = g_strconcat(hash, ".png", NULL);
    char *thumb_path_normal = g_build_filename(g_get_user_cache_dir(), "thumbnails", "normal", hash_filename, NULL);
    char *thumb_path_large = g_build_filename(g_get_user_cache_dir(), "thumbnails", "large", hash_filename, NULL);

    if (thumb_path_large && size > 128) {
        pix = gdk_pixbuf_new_from_file_at_scale(thumb_path_large, size, size, TRUE, NULL);
    }
    if (!pix && thumb_path_normal) {
        pix = gdk_pixbuf_new_from_file_at_scale(thumb_path_normal, size, size, TRUE, NULL);
    }

    if (!pix) {
        const char *ext = strrchr(full_path, '.');
        gboolean is_mp3 = ext && (g_ascii_strcasecmp(ext, ".mp3") == 0 || g_ascii_strcasecmp(ext, ".flac") == 0);
        gboolean is_video = ext && (g_ascii_strcasecmp(ext, ".mp4") == 0 ||
                                   g_ascii_strcasecmp(ext, ".mkv") == 0 ||
                                   g_ascii_strcasecmp(ext, ".avi") == 0 ||
                                   g_ascii_strcasecmp(ext, ".webm") == 0 ||
                                   g_ascii_strcasecmp(ext, ".mov") == 0);

        gboolean is_image = ext && (
            g_ascii_strcasecmp(ext, ".png") == 0 || g_ascii_strcasecmp(ext, ".jpg") == 0 ||
            g_ascii_strcasecmp(ext, ".jpeg") == 0 || g_ascii_strcasecmp(ext, ".gif") == 0 ||
            g_ascii_strcasecmp(ext, ".webp") == 0 || g_ascii_strcasecmp(ext, ".bmp") == 0 ||
            g_ascii_strcasecmp(ext, ".svg") == 0 || g_ascii_strcasecmp(ext, ".ico") == 0 ||
            g_ascii_strcasecmp(ext, ".tiff") == 0 || g_ascii_strcasecmp(ext, ".tif") == 0
        );

        goffset src_file_size = 0;
        gboolean is_svg_file = ext && (g_ascii_strcasecmp(ext, ".svg") == 0);
        if (is_mp3 || is_video) {
            if (acquire_ffmpeg_slot(gen_id)) {
                static gint tmp_counter = 0;
                gint tid = g_atomic_int_add(&tmp_counter, 1);
                char *tmp_img = g_strdup_printf("/tmp/fm_cover_%ld_%d_%u.jpg", (long)getpid(), tid, g_random_int());
                gint exit_status = -1;
                if (is_mp3) {
                    char *argv[] = { "ffmpeg", "-y", "-i", (char *)full_path, "-an", "-vcodec", "copy", tmp_img, NULL };
                    if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                                     NULL, NULL, NULL, NULL, &exit_status, NULL) && exit_status == 0) {
                        g_mutex_lock(&app.pixbuf_mutex);
                        pix = gdk_pixbuf_new_from_file_at_scale(tmp_img, size, size, TRUE, NULL);
                        g_mutex_unlock(&app.pixbuf_mutex);
                    }
                } else {
                    char *argv[] = { "ffmpeg", "-y", "-ss", "00:00:02", "-i", (char *)full_path, "-vframes", "1", tmp_img, NULL };
                    if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                                     NULL, NULL, NULL, NULL, &exit_status, NULL) && exit_status == 0) {
                        g_mutex_lock(&app.pixbuf_mutex);
                        pix = gdk_pixbuf_new_from_file_at_scale(tmp_img, size, size, TRUE, NULL);
                        g_mutex_unlock(&app.pixbuf_mutex);
                    }
                    if (!pix) {
                        char *argv0[] = { "ffmpeg", "-y", "-ss", "00:00:00", "-i", (char *)full_path, "-vframes", "1", tmp_img, NULL };
                        if (g_spawn_sync(NULL, argv0, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                                         NULL, NULL, NULL, NULL, &exit_status, NULL) && exit_status == 0) {
                            g_mutex_lock(&app.pixbuf_mutex);
                            pix = gdk_pixbuf_new_from_file_at_scale(tmp_img, size, size, TRUE, NULL);
                            g_mutex_unlock(&app.pixbuf_mutex);
                        }
                    }
                }
                unlink(tmp_img);
                g_free(tmp_img);
                release_ffmpeg_slot();
            }
        } else {
            struct stat st;
            if (stat(full_path, &st) == 0 && S_ISREG(st.st_mode) &&
                st.st_size > 0 && st.st_size <= (50LL * 1024 * 1024)) {
                src_file_size = (goffset)st.st_size;
                gboolean is_svg = ext && (g_ascii_strcasecmp(ext, ".svg") == 0);
                gboolean needs_lock = !is_image ||
                    (ext && (g_ascii_strcasecmp(ext, ".tif") == 0 || g_ascii_strcasecmp(ext, ".tiff") == 0));

                if (is_svg) {
                    pix = gdk_pixbuf_new_from_file_at_scale(full_path, size, size, TRUE, NULL);
                } else if (needs_lock) {
                    int iw = 0, ih = 0;
                    g_mutex_lock(&app.pixbuf_mutex);
                    if (gdk_pixbuf_get_file_info(full_path, &iw, &ih) != NULL) {
                        if (iw > 0 && ih > 0 && iw <= 16000 && ih <= 16000 &&
                            ((guint64)iw * (guint64)ih) <= 80000000ULL) {
                            pix = gdk_pixbuf_new_from_file_at_scale(full_path, size, size, TRUE, NULL);
                        }
                    } else if (is_image) {
                        pix = gdk_pixbuf_new_from_file_at_scale(full_path, size, size, TRUE, NULL);
                    }
                    g_mutex_unlock(&app.pixbuf_mutex);
                } else {
                    int iw = 0, ih = 0;
                    if (gdk_pixbuf_get_file_info(full_path, &iw, &ih) != NULL) {
                        if (iw > 0 && ih > 0 && iw <= 16000 && ih <= 16000 &&
                            ((guint64)iw * (guint64)ih) <= 80000000ULL) {
                            pix = gdk_pixbuf_new_from_file_at_scale(full_path, size, size, TRUE, NULL);
                        }
                    } else if (is_image) {
                        pix = gdk_pixbuf_new_from_file_at_scale(full_path, size, size, TRUE, NULL);
                    }
                }
            }
        }

        if (pix && thumb_path_normal && (is_mp3 || is_video || is_svg_file || src_file_size > 65536)) {
            static gsize dir_init_once = 0;
            if (g_once_init_enter(&dir_init_once)) {
                char *normal_dir = g_build_filename(g_get_user_cache_dir(), "thumbnails", "normal", NULL);
                if (normal_dir) {
                    g_mkdir_with_parents(normal_dir, 0755);
                    g_free(normal_dir);
                }
                g_once_init_leave(&dir_init_once, 1);
            }
            gdk_pixbuf_save(pix, thumb_path_normal, "png", NULL, "compression", "1", NULL);
        }
    }

    if (thumb_path_normal) g_free(thumb_path_normal);
    if (thumb_path_large) g_free(thumb_path_large);
    if (hash_filename) g_free(hash_filename);
    if (checksum) g_checksum_free(checksum);
    if (uri) g_free(uri);
    if (resolved_path) free(resolved_path);

    return pix;
}

typedef struct {
    char *full_path;
    GdkPixbuf *pixbuf;
    int row_idx;
    guint gen_id;
} ThumbnailResult;

static void free_thumbnail_result(ThumbnailResult *res) {
    if (!res) return;
    if (res->pixbuf) g_object_unref(res->pixbuf);
    g_free(res->full_path);
    g_free(res);
}

static gboolean flush_thumbnail_results_idle(gpointer data) {
    (void)data;
    if (app.is_quitting || !app.thumb_result_queue) {
        g_atomic_int_set(&app.thumb_flush_scheduled, 0);
        return G_SOURCE_REMOVE;
    }

    pthread_mutex_lock(&app.state_mutex);
    guint current_gen = app.generation_id;
    pthread_mutex_unlock(&app.state_mutex);

    GtkTreeModel *model = app.list_store ? GTK_TREE_MODEL(app.list_store) : NULL;
    gint qlen = g_async_queue_length(app.thumb_result_queue);
    int max_batch = (qlen > 120) ? 250 : 60;
    int max_pop = max_batch * 2;
    int updated = 0;
    int popped = 0;
    ThumbnailResult *res = NULL;

    while (updated < max_batch && popped < max_pop && (res = g_async_queue_try_pop(app.thumb_result_queue)) != NULL) {
        popped++;
        if (res->gen_id == current_gen && model && app.row_idx_map) {
            gpointer rval = g_hash_table_lookup(app.row_idx_map, res->full_path);
            int ridx = rval ? (GPOINTER_TO_INT(rval) - 1) : -1;
            GtkTreeIter iter;
            if (ridx >= 0 && gtk_tree_model_iter_nth_child(model, &iter, NULL, ridx)) {
                gtk_list_store_set(app.list_store, &iter, COL_PIXBUF, res->pixbuf, -1);
                updated++;
            }
        }
        free_thumbnail_result(res);
    }

    gint rem = g_async_queue_length(app.thumb_result_queue);
    guint delay_ms = (rem > 120) ? 100 : 20;
    if (rem > 0 && !app.is_quitting) {
        g_timeout_add_full(G_PRIORITY_LOW, delay_ms, flush_thumbnail_results_idle, NULL, NULL);
        return G_SOURCE_REMOVE;
    }

    g_atomic_int_set(&app.thumb_flush_scheduled, 0);
    if (g_async_queue_length(app.thumb_result_queue) > 0 && !app.is_quitting) {
        if (g_atomic_int_compare_and_exchange(&app.thumb_flush_scheduled, 0, 1)) {
            g_timeout_add_full(G_PRIORITY_LOW, 20, flush_thumbnail_results_idle, NULL, NULL);
        }
    }
    return G_SOURCE_REMOVE;
}

static void thumbnail_worker_thread(gpointer data, gpointer user_data) {
    (void)user_data;
    ThumbnailTask *task = data;
    if (!task) return;

    pthread_mutex_lock(&app.state_mutex);
    guint current_gen = app.generation_id;
    gboolean quitting = app.is_quitting;
    pthread_mutex_unlock(&app.state_mutex);

    if (!quitting && task->gen_id == current_gen) {
        GdkPixbuf *pix = get_heavy_thumbnail(task->full_path, task->icon_size, task->gen_id);

        pthread_mutex_lock(&app.state_mutex);
        guint latest_gen = app.generation_id;
        quitting = app.is_quitting;
        pthread_mutex_unlock(&app.state_mutex);

        if (!quitting && task->gen_id == latest_gen && pix && app.thumb_result_queue) {
            ThumbnailResult *res = g_new0(ThumbnailResult, 1);
            res->full_path = g_strdup(task->full_path);
            res->pixbuf = pix;
            res->row_idx = task->row_idx;
            res->gen_id = task->gen_id;
            g_async_queue_push(app.thumb_result_queue, res);
            if (g_atomic_int_compare_and_exchange(&app.thumb_flush_scheduled, 0, 1)) {
                g_idle_add_full(G_PRIORITY_LOW, flush_thumbnail_results_idle, NULL, NULL);
            }
        } else {
            if (pix) g_object_unref(pix);
        }
    }
    g_free(task->full_path);
    g_free(task);
}

static void init_default_binds(void) {
    app.binds[ACT_OPEN]           = (Keybind){"open",           "Open File/Folder",       GDK_KEY_Return,    0};
    app.binds[ACT_NEW_FILE]       = (Keybind){"new_file",       "New File",               GDK_KEY_n,         GDK_CONTROL_MASK};
    app.binds[ACT_NEW_DIR]        = (Keybind){"new_dir",        "New Directory",          GDK_KEY_n,         GDK_CONTROL_MASK | GDK_SHIFT_MASK};
    app.binds[ACT_RENAME]         = (Keybind){"rename",         "Rename",                 GDK_KEY_3,         GDK_CONTROL_MASK};
    app.binds[ACT_TRASH]          = (Keybind){"trash",          "Move to Trash",          GDK_KEY_Delete,    0};
    app.binds[ACT_COPY]           = (Keybind){"copy",           "Copy",                   GDK_KEY_c,         GDK_CONTROL_MASK};
    app.binds[ACT_CUT]            = (Keybind){"cut",            "Cut",                    GDK_KEY_x,         GDK_CONTROL_MASK};
    app.binds[ACT_PASTE]          = (Keybind){"paste",          "Paste",                  GDK_KEY_v,         GDK_CONTROL_MASK};
    app.binds[ACT_UNDO]           = (Keybind){"undo",           "Undo",                   GDK_KEY_z,         GDK_CONTROL_MASK};
    app.binds[ACT_TERM]           = (Keybind){"terminal",       "Open Terminal",          GDK_KEY_t,         GDK_CONTROL_MASK};
    app.binds[ACT_UP]             = (Keybind){"up",             "Parent Directory",       GDK_KEY_BackSpace, 0};
    app.binds[ACT_HOME]           = (Keybind){"home",           "Home Directory",         GDK_KEY_Tab,       GDK_CONTROL_MASK};
    app.binds[ACT_BACK]           = (Keybind){"back",           "History Back",           GDK_KEY_Left,      GDK_MOD1_MASK};
    app.binds[ACT_FORWARD]        = (Keybind){"forward",        "History Forward",        GDK_KEY_Right,     GDK_MOD1_MASK};
    app.binds[ACT_REFRESH]        = (Keybind){"refresh",        "Refresh",                GDK_KEY_r,         GDK_CONTROL_MASK};
    app.binds[ACT_HIDDEN]         = (Keybind){"hidden",         "Toggle Hidden",          GDK_KEY_h,         GDK_CONTROL_MASK | GDK_SHIFT_MASK};
    app.binds[ACT_FOCUS_PATH]     = (Keybind){"focus_path",     "Focus Path Bar",         GDK_KEY_l,         GDK_CONTROL_MASK | GDK_SHIFT_MASK};
    app.binds[ACT_SEARCH_BROOT]   = (Keybind){"search_broot",   "Fuzzy Search (Broot)",   GDK_KEY_f,         GDK_CONTROL_MASK};
    app.binds[ACT_SEARCH_CONTENT] = (Keybind){"search_content", "Content Search (rg)",    GDK_KEY_f,         GDK_CONTROL_MASK | GDK_SHIFT_MASK};
    app.binds[ACT_DISK_USAGE]     = (Keybind){"disk_usage",     "Disk Usage (dua)",       GDK_KEY_y,         GDK_CONTROL_MASK};
    app.binds[ACT_PIN_CURRENT]    = (Keybind){"pin_current",    "Pin Current Dir",        GDK_KEY_d,         GDK_CONTROL_MASK};
    app.binds[ACT_SETTINGS]       = (Keybind){"settings",       "Preferences",            GDK_KEY_comma,     GDK_CONTROL_MASK};
    app.binds[ACT_CUSTOM_MENU_CFG]= (Keybind){"custom_menu",    "Custom Actions",         GDK_KEY_comma,     GDK_MOD1_MASK};
    app.binds[ACT_VIEW_LIST]      = (Keybind){"view_list",      "List View",              GDK_KEY_1,         GDK_CONTROL_MASK};
    app.binds[ACT_VIEW_ICONS]     = (Keybind){"view_icons",     "Icon View",              GDK_KEY_2,         GDK_CONTROL_MASK};
}

static void save_config(void) {
    GKeyFile *kf = g_key_file_new();
    g_key_file_set_string(kf,  "General", "terminal", app.terminal_cmd ? app.terminal_cmd : "l-term");
    g_key_file_set_boolean(kf, "General", "show_hidden", app.show_hidden);
    g_key_file_set_integer(kf, "General", "view_mode", (int)app.view_mode);
    g_key_file_set_integer(kf, "General", "sort_mode", (int)app.sort_mode);
    g_key_file_set_integer(kf, "General", "icon_size", app.icon_size);

    for (int i = 0; i < ACT_COUNT; i++) {
        if (!app.binds[i].id) continue;
        char *accel = gtk_accelerator_name(app.binds[i].keyval, app.binds[i].mods);
        if (accel) {
            g_key_file_set_string(kf, "Keybinds", app.binds[i].id, accel);
            g_free(accel);
        }
    }

    g_key_file_remove_group(kf, "CustomActions", NULL);
    int idx = 0;
    for (GList *l = app.custom_actions; l != NULL; l = l->next, idx++) {
        CustomAction *ca = l->data;
        char key_name[32];
        snprintf(key_name, sizeof(key_name), "action_%d", idx);
        char *val = g_strdup_printf("%s|%s", ca->name, ca->command);
        g_key_file_set_string(kf, "CustomActions", key_name, val);
        g_free(val);
    }

    char *dir = g_path_get_dirname(app.config_path);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);

    g_key_file_save_to_file(kf, app.config_path, NULL);
    g_key_file_free(kf);
}

static void load_config(void) {
    init_default_binds();
    const char *conf_dir = g_get_user_config_dir();
    app.config_path = g_build_filename(conf_dir, "fm", "config.ini", NULL);

    GKeyFile *kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, app.config_path, G_KEY_FILE_NONE, NULL)) {
        app.terminal_cmd = g_strdup("l-term");
        app.show_hidden = FALSE;
        app.view_mode = VIEW_MODE_ICONS;
        app.sort_mode = SORT_NAME_ASC;
        app.icon_size = 80;
        save_config();
        g_key_file_free(kf);
        return;
    }

    char *term = g_key_file_get_string(kf, "General", "terminal", NULL);
    app.terminal_cmd = term ? term : g_strdup("l-term");
    app.show_hidden = g_key_file_get_boolean(kf, "General", "show_hidden", NULL);
    app.view_mode = (ViewMode)g_key_file_get_integer(kf, "General", "view_mode", NULL);
    app.sort_mode = (SortMode)g_key_file_get_integer(kf, "General", "sort_mode", NULL);
    app.icon_size = g_key_file_get_integer(kf, "General", "icon_size", NULL);
    if (app.icon_size < 32) app.icon_size = 80;

    for (int i = 0; i < ACT_COUNT; i++) {
        if (!app.binds[i].id) continue;
        char *accel = g_key_file_get_string(kf, "Keybinds", app.binds[i].id, NULL);
        if (accel) {
            guint k = 0;
            GdkModifierType m = 0;
            gtk_accelerator_parse(accel, &k, &m);
            if (k != 0) {
                app.binds[i].keyval = k;
                app.binds[i].mods = m;
            }
            g_free(accel);
        }
    }

    gsize n_keys = 0;
    char **keys = g_key_file_get_keys(kf, "CustomActions", &n_keys, NULL);
    if (keys) {
        for (gsize i = 0; i < n_keys; i++) {
            char *val = g_key_file_get_string(kf, "CustomActions", keys[i], NULL);
            if (val) {
                char **parts = g_strsplit(val, "|", 2);
                if (parts[0] && parts[1]) {
                    CustomAction *ca = g_new0(CustomAction, 1);
                    ca->name = g_strdup(parts[0]);
                    ca->command = g_strdup(parts[1]);
                    app.custom_actions = g_list_append(app.custom_actions, ca);
                }
                g_strfreev(parts);
                g_free(val);
            }
        }
        g_strfreev(keys);
    }

    g_key_file_free(kf);
}

static gboolean delete_recursive_cancellable(GFile *file, GCancellable *cancellable, GError **error) {
    if (g_cancellable_set_error_if_cancelled(cancellable, error)) {
        return FALSE;
    }

    GFileType type = g_file_query_file_type(file, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancellable);
    if (type == G_FILE_TYPE_DIRECTORY) {
        GFileEnumerator *en = g_file_enumerate_children(file, G_FILE_ATTRIBUTE_STANDARD_NAME,
                                                        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancellable, error);
        if (!en) return FALSE;
        GFileInfo *info;
        while ((info = g_file_enumerator_next_file(en, cancellable, error)) != NULL) {
            GFile *child = g_file_get_child(file, g_file_info_get_name(info));
            gboolean ok = delete_recursive_cancellable(child, cancellable, error);
            g_object_unref(child);
            g_object_unref(info);
            if (!ok) {
                g_object_unref(en);
                return FALSE;
            }
        }
        g_object_unref(en);
    }
    return g_file_delete(file, cancellable, error);
}

static gboolean delete_recursive(GFile *file, GError **error) {
    return delete_recursive_cancellable(file, NULL, error);
}

typedef struct {
    GtkWidget *dialog;
    GtkWidget *status_label;
    GtkWidget *progress_bar;
    GCancellable *cancellable;
    pthread_mutex_t lock;
    char *current_file_text;
    gboolean done;
    gboolean cancelled;
    int success_count;
    char *error_message;
    gboolean is_move;
    GdkDragContext *drag_context;
    guint32 drag_time;
    gboolean use_drag_finish;
} FileOpProgressCtx;

typedef struct {
    GList *src_paths;
    char *dest_dir;
    gboolean is_move;
    FileOpProgressCtx *pctx;
} FileOpWorkerArgs;

static void set_file_op_status_threadsafe(FileOpProgressCtx *pctx, const char *text) {
    if (!pctx || !text) return;
    pthread_mutex_lock(&pctx->lock);
    g_free(pctx->current_file_text);
    pctx->current_file_text = g_strdup(text);
    pthread_mutex_unlock(&pctx->lock);
}

static void copy_progress_cb(goffset current_num_bytes, goffset total_num_bytes, gpointer user_data) {
    (void)current_num_bytes;
    (void)total_num_bytes;
    FileOpProgressCtx *pctx = user_data;
    if (!pctx) return;
    if (g_cancellable_is_cancelled(pctx->cancellable)) {
        pctx->cancelled = TRUE;
    }
}

static gboolean copy_recursive_cancellable(GFile *src, GFile *dst, GFileCopyFlags flags,
                                          FileOpProgressCtx *pctx, GError **error) {
    if (g_cancellable_set_error_if_cancelled(pctx->cancellable, error)) {
        pctx->cancelled = TRUE;
        return FALSE;
    }

    char *base = g_file_get_basename(src);
    if (base) {
        char *msg = g_strdup_printf("%s: %s", pctx->is_move ? "Moving" : "Copying", base);
        set_file_op_status_threadsafe(pctx, msg);
        g_free(msg);
        g_free(base);
    }

    GFileType type = g_file_query_file_type(src, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, pctx->cancellable);

    if (type == G_FILE_TYPE_DIRECTORY) {
        GError *dir_err = NULL;
        if (!g_file_make_directory_with_parents(dst, pctx->cancellable, &dir_err)) {
            if (!g_error_matches(dir_err, G_IO_ERROR, G_IO_ERROR_EXISTS)) {
                g_propagate_error(error, dir_err);
                return FALSE;
            }
            g_clear_error(&dir_err);
        }

        GFileEnumerator *en = g_file_enumerate_children(
            src,
            G_FILE_ATTRIBUTE_STANDARD_NAME,
            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
            pctx->cancellable,
            error
        );
        if (!en) return FALSE;

        GFileInfo *info;
        while ((info = g_file_enumerator_next_file(en, pctx->cancellable, error)) != NULL) {
            const char *name = g_file_info_get_name(info);
            GFile *child_src = g_file_get_child(src, name);
            GFile *child_dst = g_file_get_child(dst, name);

            gboolean ok = copy_recursive_cancellable(child_src, child_dst, flags, pctx, error);

            g_object_unref(child_src);
            g_object_unref(child_dst);
            g_object_unref(info);

            if (!ok) {
                g_object_unref(en);
                return FALSE;
            }
        }

        g_object_unref(en);
        return TRUE;
    }

    return g_file_copy(src, dst, flags, pctx->cancellable, copy_progress_cb, pctx, error);
}

typedef struct {
    gint ref_count;
    char *src_path;
    char *dest_dir;
    GMutex mutex;
    GCond cond;
    gboolean response_ready;
    gboolean overwrite_yes;
    gboolean cancelled;
} OverwritePromptData;

static void overwrite_prompt_unref(OverwritePromptData *d) {
    if (!d) return;
    if (g_atomic_int_dec_and_test(&d->ref_count)) {
        g_mutex_clear(&d->mutex);
        g_cond_clear(&d->cond);
        g_free(d->src_path);
        g_free(d->dest_dir);
        g_free(d);
    }
}

static gboolean prompt_overwrite_in_main(gpointer user_data) {
    OverwritePromptData *d = user_data;
    g_mutex_lock(&d->mutex);
    gboolean skip = d->cancelled || app.is_quitting || !app.window;
    g_mutex_unlock(&d->mutex);

    gboolean yes = FALSE;
    if (!skip) {
        char *basename = g_path_get_basename(d->src_path);
        GtkWidget *dialog = gtk_message_dialog_new(
            GTK_WINDOW(app.window),
            GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
            GTK_MESSAGE_QUESTION,
            GTK_BUTTONS_NONE,
            "File already exists: %s", basename
        );
        gtk_message_dialog_format_secondary_text(
            GTK_MESSAGE_DIALOG(dialog),
            "A file with the same name already exists in this folder. Do you want to overwrite it or skip?"
        );
        gtk_dialog_add_button(GTK_DIALOG(dialog), "Skip", GTK_RESPONSE_NO);
        gtk_dialog_add_button(GTK_DIALOG(dialog), "Overwrite", GTK_RESPONSE_YES);

        int response = gtk_dialog_run(GTK_DIALOG(dialog));
        gtk_widget_destroy(dialog);
        g_free(basename);
        yes = (response == GTK_RESPONSE_YES);
    }

    g_mutex_lock(&d->mutex);
    d->overwrite_yes = yes;
    d->response_ready = TRUE;
    g_cond_signal(&d->cond);
    g_mutex_unlock(&d->mutex);

    overwrite_prompt_unref(d);
    return G_SOURCE_REMOVE;
}

static gboolean ask_overwrite_from_worker(const char *src_path, const char *dest_dir, FileOpProgressCtx *pctx) {
    OverwritePromptData *d = g_new0(OverwritePromptData, 1);
    d->ref_count = 2;
    d->src_path = g_strdup(src_path);
    d->dest_dir = g_strdup(dest_dir);
    g_mutex_init(&d->mutex);
    g_cond_init(&d->cond);

    g_idle_add(prompt_overwrite_in_main, d);

    gboolean result = FALSE;
    g_mutex_lock(&d->mutex);
    while (!d->response_ready) {
        if (g_cancellable_is_cancelled(pctx->cancellable) || app.is_quitting) {
            d->cancelled = TRUE;
            break;
        }
        gint64 end_time = g_get_monotonic_time() + 50000;
        g_cond_wait_until(&d->cond, &d->mutex, end_time);
    }
    result = (!d->cancelled && d->overwrite_yes);
    g_mutex_unlock(&d->mutex);

    overwrite_prompt_unref(d);
    return result;
}

static gpointer file_op_worker_thread(gpointer data) {
    FileOpWorkerArgs *args = data;
    FileOpProgressCtx *pctx = args->pctx;

    for (GList *l = args->src_paths; l != NULL; l = l->next) {
        if (g_cancellable_is_cancelled(pctx->cancellable)) {
            pctx->cancelled = TRUE;
            break;
        }

        const char *src_path = (const char *)l->data;
        if (!src_path) continue;

        char *basename = g_path_get_basename(src_path);
        char *dest_path = g_build_filename(args->dest_dir, basename, NULL);

        if (g_strcmp0(src_path, dest_path) == 0) {
            g_free(basename);
            g_free(dest_path);
            continue;
        }

        gboolean skip = FALSE;
        if (g_file_test(dest_path, G_FILE_TEST_EXISTS)) {
            gboolean overwrite = ask_overwrite_from_worker(src_path, args->dest_dir, pctx);
            if (!overwrite) {
                skip = TRUE;
            }
        }

        if (!skip && !g_cancellable_is_cancelled(pctx->cancellable)) {
            char *msg = g_strdup_printf("%s: %s", args->is_move ? "Moving" : "Copying", basename ? basename : src_path);
            set_file_op_status_threadsafe(pctx, msg);
            g_free(msg);

            GFile *f_src = g_file_new_for_path(src_path);
            GFile *f_dst = g_file_new_for_path(dest_path);
            GError *err = NULL;
            gboolean res = FALSE;

            GFileCopyFlags flags = G_FILE_COPY_OVERWRITE | G_FILE_COPY_NOFOLLOW_SYMLINKS;

            if (args->is_move) {
                GError *move_err = NULL;
                res = g_file_move(f_src, f_dst, flags, pctx->cancellable, copy_progress_cb, pctx, &move_err);
                if (!res && !g_cancellable_is_cancelled(pctx->cancellable)) {
                    g_clear_error(&move_err);
                    if (copy_recursive_cancellable(f_src, f_dst, flags, pctx, &err)) {
                        res = delete_recursive_cancellable(f_src, pctx->cancellable, &err);
                    }
                } else if (!res && move_err) {
                    g_propagate_error(&err, move_err);
                }
            } else {
                res = copy_recursive_cancellable(f_src, f_dst, flags, pctx, &err);
            }

            if (res) {
                pctx->success_count++;
            } else if (!g_cancellable_is_cancelled(pctx->cancellable) && err && !pctx->error_message) {
                pctx->error_message = g_strdup(err->message);
            }

            if (err) g_error_free(err);
            g_object_unref(f_src);
            g_object_unref(f_dst);
        }

        g_free(basename);
        g_free(dest_path);
    }

    pctx->done = TRUE;
    free_string_list(&args->src_paths);
    g_free(args->dest_dir);
    g_free(args);
    return NULL;
}

static void on_file_op_cancel_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    FileOpProgressCtx *pctx = user_data;
    if (pctx && pctx->cancellable) {
        pctx->cancelled = TRUE;
        g_cancellable_cancel(pctx->cancellable);
        if (pctx->status_label && GTK_IS_LABEL(pctx->status_label)) {
            gtk_label_set_text(GTK_LABEL(pctx->status_label), "Cancelling...");
        }
    }
}

static gboolean on_file_op_delete_event(GtkWidget *w, GdkEvent *ev, gpointer user_data) {
    (void)w; (void)ev;
    on_file_op_cancel_clicked(NULL, user_data);
    return TRUE;
}

static gboolean on_file_op_progress_tick(gpointer user_data) {
    FileOpProgressCtx *pctx = user_data;
    if (!pctx) return G_SOURCE_REMOVE;

    if (pctx->progress_bar && GTK_IS_PROGRESS_BAR(pctx->progress_bar)) {
        gtk_progress_bar_pulse(GTK_PROGRESS_BAR(pctx->progress_bar));
    }

    pthread_mutex_lock(&pctx->lock);
    if (pctx->current_file_text && pctx->status_label && GTK_IS_LABEL(pctx->status_label)) {
        gtk_label_set_text(GTK_LABEL(pctx->status_label), pctx->current_file_text);
    }
    pthread_mutex_unlock(&pctx->lock);

    if (pctx->done) {
        if (pctx->dialog && GTK_IS_WIDGET(pctx->dialog)) {
            gtk_widget_destroy(pctx->dialog);
            pctx->dialog = NULL;
        }

        refresh_dir();

        if (pctx->error_message) {
            set_status("Error: %s", pctx->error_message);
        } else if (pctx->cancelled) {
            set_status("%s cancelled (%d items completed)",
                       pctx->is_move ? "Move" : "Copy", pctx->success_count);
        } else if (pctx->success_count > 0) {
            set_status("%s %d items successfully",
                       pctx->is_move ? "Moved" : "Copied", pctx->success_count);
        }

        if (pctx->use_drag_finish && pctx->drag_context) {
            gtk_drag_finish(pctx->drag_context,
                            pctx->success_count > 0 && !pctx->cancelled,
                            pctx->is_move && pctx->success_count > 0,
                            pctx->drag_time);
            g_object_unref(pctx->drag_context);
            pctx->drag_context = NULL;
        }

        pthread_mutex_destroy(&pctx->lock);
        if (pctx->cancellable) g_object_unref(pctx->cancellable);
        g_free(pctx->current_file_text);
        g_free(pctx->error_message);
        g_free(pctx);
        return G_SOURCE_REMOVE;
    }

    return G_SOURCE_CONTINUE;
}

static void start_file_operations_with_progress(GList *src_paths, const char *dest_dir, gboolean is_move,
                                               GdkDragContext *drag_context, guint32 drag_time, gboolean use_drag_finish) {
    if (!src_paths || !dest_dir) {
        free_string_list(&src_paths);
        if (use_drag_finish && drag_context) {
            gtk_drag_finish(drag_context, FALSE, FALSE, drag_time);
        }
        return;
    }

    GtkWidget *dlg = gtk_dialog_new();
    gtk_window_set_transient_for(GTK_WINDOW(dlg), GTK_WINDOW(app.window));
    gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_title(GTK_WINDOW(dlg), is_move ? "Moving files..." : "Copying files...");
    gtk_window_set_default_size(GTK_WINDOW(dlg), 380, 120);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(content), 16);
    gtk_box_set_spacing(GTK_BOX(content), 12);

    GtkWidget *lbl = gtk_label_new(is_move ? "Preparing to move..." : "Preparing to copy...");
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_MIDDLE);

    GtkWidget *pbar = gtk_progress_bar_new();

    GtkWidget *cancel_btn = gtk_button_new_with_label("Cancel");
    gtk_widget_set_halign(cancel_btn, GTK_ALIGN_END);

    gtk_box_pack_start(GTK_BOX(content), lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), pbar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), cancel_btn, FALSE, FALSE, 0);
    gtk_widget_show_all(dlg);

    FileOpProgressCtx *pctx = g_new0(FileOpProgressCtx, 1);
    pctx->dialog = dlg;
    pctx->status_label = lbl;
    pctx->progress_bar = pbar;
    pctx->cancellable = g_cancellable_new();
    pthread_mutex_init(&pctx->lock, NULL);
    pctx->current_file_text = g_strdup(is_move ? "Preparing to move..." : "Preparing to copy...");
    pctx->is_move = is_move;
    pctx->drag_context = (use_drag_finish && drag_context) ? g_object_ref(drag_context) : NULL;
    pctx->drag_time = drag_time;
    pctx->use_drag_finish = use_drag_finish;

    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_file_op_cancel_clicked), pctx);
    g_signal_connect(dlg, "delete-event", G_CALLBACK(on_file_op_delete_event), pctx);

    FileOpWorkerArgs *args = g_new0(FileOpWorkerArgs, 1);
    args->src_paths = src_paths;
    args->dest_dir = g_strdup(dest_dir);
    args->is_move = is_move;
    args->pctx = pctx;

    GThread *ft = g_thread_new("file-op-worker", file_op_worker_thread, args);
    if (ft) g_thread_unref(ft);
    g_timeout_add(100, on_file_op_progress_tick, pctx);
}

static void on_view_drag_data_received(GtkWidget *widget, GdkDragContext *context, gint x, gint y, GtkSelectionData *selection_data, guint info, guint time, gpointer user_data) {
    (void)widget; (void)info; (void)user_data;
    const guchar *data = gtk_selection_data_get_data(selection_data);
    if (!data || *data == '\0') {
        gdk_drag_status(context, 0, time);
        gtk_drag_finish(context, FALSE, FALSE, time);
        return;
    }

    gchar **uris = gtk_selection_data_get_uris(selection_data);
    if (!uris) {
        gtk_drag_finish(context, FALSE, FALSE, time);
        return;
    }

    if (is_in_trash()) {
        int count = 0;
        for (int i = 0; uris[i] != NULL; i++) {
            char *src_path = g_filename_from_uri(uris[i], NULL, NULL);
            if (!src_path) continue;
            GFile *f = g_file_new_for_path(src_path);
            if (g_file_trash(f, NULL, NULL)) count++;
            g_object_unref(f);
            g_free(src_path);
        }
        g_strfreev(uris);
        gtk_drag_finish(context, count > 0, count > 0, time);
        if (count > 0) {
            load_bookmarks();
            refresh_dir();
            set_status("Moved %d items to Trash", count);
        }
        return;
    }

    char *dest_dir = g_strdup(app.current_dir);
    if (app.view_mode == VIEW_MODE_LIST) {
        GtkTreePath *path = NULL;
        GtkTreeView *tv = GTK_TREE_VIEW(app.tree_view);
        if (gtk_tree_view_get_path_at_pos(tv, x, y, &path, NULL, NULL, NULL)) {
            GtkTreeModel *model = GTK_TREE_MODEL(app.list_store);
            GtkTreeIter iter;
            if (gtk_tree_model_get_iter(model, &iter, path)) {
                gboolean is_dir = FALSE;
                char *fpath = NULL;
                gtk_tree_model_get(model, &iter, COL_IS_DIR, &is_dir, COL_FULL_PATH, &fpath, -1);
                if (is_dir && fpath) {
                    g_free(dest_dir);
                    dest_dir = g_strdup(fpath);
                }
                g_free(fpath);
            }
            gtk_tree_path_free(path);
        }
    } else {
        GtkTreePath *path = gtk_icon_view_get_path_at_pos(GTK_ICON_VIEW(app.icon_view), x, y);
        if (path) {
            GtkTreeModel *model = GTK_TREE_MODEL(app.list_store);
            GtkTreeIter iter;
            if (gtk_tree_model_get_iter(model, &iter, path)) {
                gboolean is_dir = FALSE;
                char *fpath = NULL;
                gtk_tree_model_get(model, &iter, COL_IS_DIR, &is_dir, COL_FULL_PATH, &fpath, -1);
                if (is_dir && fpath) {
                    g_free(dest_dir);
                    dest_dir = g_strdup(fpath);
                }
                g_free(fpath);
            }
            gtk_tree_path_free(path);
        }
    }

    GdkDragAction action = gdk_drag_context_get_selected_action(context);
    gboolean is_move = (action == GDK_ACTION_MOVE);

    GList *src_list = NULL;
    for (int i = 0; uris[i] != NULL; i++) {
        char *src_path = g_filename_from_uri(uris[i], NULL, NULL);
        if (!src_path) continue;
        src_list = g_list_append(src_list, src_path);
    }

    start_file_operations_with_progress(src_list, dest_dir, is_move, context, time, TRUE);

    g_strfreev(uris);
    g_free(dest_dir);
}

typedef struct {
    gdouble start_x;
    gdouble start_y;
    gboolean dragging_active;
} DragState;

static DragState drag_state = {0};

static gboolean on_view_button_press(GtkWidget *widget, GdkEventButton *ev, gpointer data) {
    (void)data;
    if (ev->button == 8) {
        go_back();
        return TRUE;
    }
    if (ev->button == 9) {
        go_forward();
        return TRUE;
    }

    if (ev->button == GDK_BUTTON_PRIMARY && ev->type == GDK_2BUTTON_PRESS) {
        open_currently_selected();
        return TRUE;
    }

    if (ev->button == GDK_BUTTON_PRIMARY && ev->type == GDK_BUTTON_PRESS) {
        drag_state.start_x = ev->x;
        drag_state.start_y = ev->y;
        drag_state.dragging_active = FALSE;
    }

    if (ev->type == GDK_BUTTON_PRESS && ev->button == 3) {
        if (GTK_IS_TREE_VIEW(widget)) {
            GtkTreePath *path = NULL;
            GtkTreeView *tv = GTK_TREE_VIEW(widget);
            gboolean clicked_on_row = gtk_tree_view_get_path_at_pos(tv, (gint)ev->x, (gint)ev->y, &path, NULL, NULL, NULL);
            if (clicked_on_row) {
                GtkTreeSelection *sel = gtk_tree_view_get_selection(tv);
                if (!gtk_tree_selection_path_is_selected(sel, path)) {
                    gtk_tree_selection_unselect_all(sel);
                    gtk_tree_selection_select_path(sel, path);
                }
                gtk_tree_path_free(path);
                return handle_context_menu(ev, TRUE);
            } else {
                if (path) gtk_tree_path_free(path);
                return handle_context_menu(ev, FALSE);
            }
        } else if (GTK_IS_ICON_VIEW(widget)) {
            GtkTreePath *path = gtk_icon_view_get_path_at_pos(GTK_ICON_VIEW(widget), (gint)ev->x, (gint)ev->y);
            if (path) {
                GtkIconView *iv = GTK_ICON_VIEW(widget);
                if (!gtk_icon_view_path_is_selected(iv, path)) {
                    gtk_icon_view_unselect_all(iv);
                    gtk_icon_view_select_path(iv, path);
                }
                gtk_tree_path_free(path);
                return handle_context_menu(ev, TRUE);
            } else {
                return handle_context_menu(ev, FALSE);
            }
        }
    }

    return FALSE;
}

static gboolean on_view_motion_notify(GtkWidget *widget, GdkEventMotion *ev, gpointer data) {
    (void)data;
    if ((ev->state & GDK_BUTTON1_MASK) && (ev->state & GDK_MOD1_MASK)) {
        if (!drag_state.dragging_active) {
            if (gtk_drag_check_threshold(widget, (gint)drag_state.start_x, (gint)drag_state.start_y, (gint)ev->x, (gint)ev->y)) {
                drag_state.dragging_active = TRUE;

                GtkTargetList *targets = gtk_target_list_new(NULL, 0);
                gtk_target_list_add_uri_targets(targets, 0);

                gtk_drag_begin_with_coordinates(
                    widget, targets,
                    GDK_ACTION_COPY | GDK_ACTION_MOVE,
                    1, (GdkEvent *)ev,
                    (gint)ev->x, (gint)ev->y
                );

                gtk_target_list_unref(targets);
            }
        }
    }
    return FALSE;
}

static gboolean on_view_button_release(GtkWidget *widget, GdkEventButton *ev, gpointer data) {
    (void)widget; (void)data;
    if (ev->button == GDK_BUTTON_PRIMARY) {
        drag_state.dragging_active = FALSE;
    }
    return FALSE;
}

static void on_view_drag_data_get(GtkWidget *widget, GdkDragContext *context, GtkSelectionData *selection_data, guint info, guint time, gpointer user_data) {
    (void)widget; (void)context; (void)info; (void)time; (void)user_data;
    GList *sel = get_selected_paths();
    if (!sel) return;

    GString *uri_list = g_string_new(NULL);
    for (GList *l = sel; l != NULL; l = l->next) {
        const char *p = (const char *)l->data;
        char *uri = g_str_has_prefix(p, "trash:///") ? g_strdup(p) : g_filename_to_uri(p, NULL, NULL);
        if (uri) {
            g_string_append_printf(uri_list, "%s\r\n", uri);
            g_free(uri);
        }
    }
    gtk_selection_data_set(selection_data, gtk_selection_data_get_target(selection_data), 8, (const guchar *)uri_list->str, (gint)uri_list->len);
    g_string_free(uri_list, TRUE);
    free_string_list(&sel);
}

static char *prompt_text(const char *title, const char *label_txt, const char *initial) {
    GtkWidget *dlg = gtk_dialog_new_with_buttons(
        title, GTK_WINDOW(app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "Cancel", GTK_RESPONSE_CANCEL,
        "OK", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);
    gtk_box_set_spacing(GTK_BOX(content), 8);

    GtkWidget *lbl = gtk_label_new(label_txt);
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    if (initial) gtk_entry_set_text(GTK_ENTRY(entry), initial);

    gtk_box_pack_start(GTK_BOX(content), lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), entry, FALSE, FALSE, 0);
    gtk_widget_show_all(dlg);

    char *res = NULL;
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        const char *txt = gtk_entry_get_text(GTK_ENTRY(entry));
        if (txt && *txt) res = g_strdup(txt);
    }
    gtk_widget_destroy(dlg);
    return res;
}

static char *get_orig_path_from_trash_info(const char *trash_file_path) {
    if (!trash_file_path) return NULL;
    if (g_str_has_prefix(trash_file_path, "trash:///")) {
        GFile *f = g_file_new_for_uri(trash_file_path);
        GFileInfo *fi = g_file_query_info(f, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH, G_FILE_QUERY_INFO_NONE, NULL, NULL);
        char *orig = NULL;
        if (fi) {
            const char *bstr = g_file_info_get_attribute_byte_string(fi, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH);
            if (bstr) orig = g_strdup(bstr);
            g_object_unref(fi);
        }
        g_object_unref(f);
        return orig;
    }

    char *base = g_path_get_basename(trash_file_path);
    char *info_name = g_strconcat(base ? base : "", ".trashinfo", NULL);
    char *info_dir = get_local_trash_info_dir();
    char *info_path = g_build_filename(info_dir, info_name, NULL);
    g_free(base);
    g_free(info_name);
    g_free(info_dir);

    GKeyFile *kf = g_key_file_new();
    char *orig_path = NULL;
    if (g_key_file_load_from_file(kf, info_path, G_KEY_FILE_NONE, NULL)) {
        char *raw_path = g_key_file_get_string(kf, "Trash Info", "Path", NULL);
        if (raw_path) {
            char *unescaped = g_uri_unescape_string(raw_path, NULL);
            if (unescaped) {
                if (g_path_is_absolute(unescaped)) {
                    orig_path = unescaped;
                } else {
                    orig_path = g_build_filename(g_get_home_dir(), unescaped, NULL);
                    g_free(unescaped);
                }
            }
            g_free(raw_path);
        }
    }
    g_key_file_free(kf);
    g_free(info_path);
    return orig_path;
}

static void perform_undo(void) {
    if (!app.undo_stack) {
        set_status("Nothing to undo");
        return;
    }

    UndoOp *op = app.undo_stack->data;
    app.undo_stack = g_list_delete_link(app.undo_stack, app.undo_stack);

    GError *err = NULL;
    gboolean ok = FALSE;

    switch (op->type) {
        case UNDO_TRASH:
        case UNDO_RESTORE: {
            char *parent = g_path_get_dirname(op->dst);
            if (parent) {
                g_mkdir_with_parents(parent, 0755);
                g_free(parent);
            }
            GFile *f_trash = make_gfile(op->src);
            GFile *f_orig = make_gfile(op->dst);
            ok = g_file_move(f_trash, f_orig, G_FILE_COPY_NONE, NULL, NULL, NULL, &err);
            if (ok) {
                if (!g_str_has_prefix(op->src, "trash:///")) {
                    char *base = g_path_get_basename(op->src);
                    char *info_name = g_strconcat(base ? base : "", ".trashinfo", NULL);
                    char *info_dir = get_local_trash_info_dir();
                    char *info_path = g_build_filename(info_dir, info_name, NULL);
                    unlink(info_path);
                    g_free(base);
                    g_free(info_name);
                    g_free(info_dir);
                    g_free(info_path);
                }
                set_status("Restored: %s", op->dst);
                load_bookmarks();
            }
            if (f_trash) g_object_unref(f_trash);
            if (f_orig) g_object_unref(f_orig);
            break;
        }
        case UNDO_RENAME:
        case UNDO_MOVE: {
            GFile *f_new = g_file_new_for_path(op->dst);
            GFile *f_old = g_file_new_for_path(op->src);
            ok = g_file_move(f_new, f_old, G_FILE_COPY_NONE, NULL, NULL, NULL, &err);
            if (ok) set_status("Reverted: %s", op->src);
            g_object_unref(f_new);
            g_object_unref(f_old);
            break;
        }
        case UNDO_COPY:
        case UNDO_CREATE: {
            GFile *f_created = g_file_new_for_path(op->dst);
            ok = delete_recursive(f_created, &err);
            if (ok) set_status("Removed: %s", op->dst);
            g_object_unref(f_created);
            break;
        }
    }

    if (!ok && err) {
        set_status("Undo error: %s", err->message);
        g_error_free(err);
    }

    free_undo_op(op);
    refresh_dir();
}

static void clipboard_get_func(GtkClipboard *clipboard, GtkSelectionData *selection_data, guint info, gpointer user_data) {
    (void)clipboard; (void)user_data;
    if (!app.clipboard_paths) return;

    if (info == 0) {
        GString *uri_list = g_string_new(NULL);
        for (GList *l = app.clipboard_paths; l != NULL; l = l->next) {
            char *uri = g_filename_to_uri((const char *)l->data, NULL, NULL);
            if (uri) {
                g_string_append_printf(uri_list, "%s\r\n", uri);
                g_free(uri);
            }
        }
        gtk_selection_data_set(selection_data, gtk_selection_data_get_target(selection_data), 8, (const guchar *)uri_list->str, (gint)uri_list->len);
        g_string_free(uri_list, TRUE);
    } else if (info == 1) {
        GString *txt = g_string_new(NULL);
        for (GList *l = app.clipboard_paths; l != NULL; l = l->next) {
            g_string_append_printf(txt, "%s\n", (const char *)l->data);
        }
        gtk_selection_data_set_text(selection_data, txt->str, (gint)txt->len);
        g_string_free(txt, TRUE);
    }
}

static void clipboard_clear_func(GtkClipboard *clipboard, gpointer user_data) {
    (void)clipboard; (void)user_data;
}

static GList *get_clipboard_paths_from_system(void) {
    GtkClipboard *clip = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    GList *paths = NULL;

    GtkSelectionData *sdata = gtk_clipboard_wait_for_contents(clip, gdk_atom_intern("text/uri-list", FALSE));
    if (sdata) {
        gchar **uris = gtk_selection_data_get_uris(sdata);
        if (uris) {
            for (int i = 0; uris[i] != NULL; i++) {
                char *path = g_filename_from_uri(uris[i], NULL, NULL);
                if (path) {
                    paths = g_list_append(paths, path);
                }
            }
            g_strfreev(uris);
        }
        gtk_selection_data_free(sdata);
    }

    if (!paths) {
        gchar *txt = gtk_clipboard_wait_for_text(clip);
        if (txt) {
            gchar **lines = g_strsplit(txt, "\n", -1);
            for (int i = 0; lines[i] != NULL; i++) {
                char *line = g_strstrip(lines[i]);
                if (*line != '\0' && g_file_test(line, G_FILE_TEST_EXISTS)) {
                    paths = g_list_append(paths, g_strdup(line));
                }
            }
            g_strfreev(lines);
            g_free(txt);
        }
    }

    return paths;
}

static void switch_view_mode(ViewMode mode) {
    app.view_mode = mode;
    save_config();
    if (app.view_mode == VIEW_MODE_LIST) {
        gtk_stack_set_visible_child_name(GTK_STACK(app.content_stack), "list");
    } else {
        gtk_stack_set_visible_child_name(GTK_STACK(app.content_stack), "icons");
    }
    populate_view_from_entries();
}

static void set_sort_mode(SortMode mode) {
    app.sort_mode = mode;
    save_config();
    refresh_dir();
}

static gboolean is_path_in_gtk_bookmarks(const char *path) {
    if (!path) return FALSE;
    char *bm_path = g_build_filename(g_get_user_config_dir(), "gtk-3.0", "bookmarks", NULL);
    if (!g_file_test(bm_path, G_FILE_TEST_EXISTS)) {
        g_free(bm_path);
        bm_path = g_build_filename(g_get_home_dir(), ".gtk-bookmarks", NULL);
    }

    char *uri = g_filename_to_uri(path, NULL, NULL);
    if (!uri) {
        g_free(bm_path);
        return FALSE;
    }

    gboolean found = FALSE;
    char *content = NULL;
    if (g_file_get_contents(bm_path, &content, NULL, NULL)) {
        char **lines = g_strsplit(content, "\n", -1);
        for (int i = 0; lines[i] != NULL; i++) {
            char *line = g_strstrip(lines[i]);
            if (*line == '\0' || *line == '#') continue;
            char *space = strchr(line, ' ');
            char *u = space ? g_strndup(line, space - line) : g_strdup(line);
            if (g_strcmp0(u, uri) == 0) {
                found = TRUE;
                g_free(u);
                break;
            }
            g_free(u);
        }
        g_strfreev(lines);
        g_free(content);
    }
    g_free(uri);
    g_free(bm_path);
    return found;
}

static void pin_path_to_bookmarks(const char *path) {
    if (!path || !g_file_test(path, G_FILE_TEST_IS_DIR)) return;
    char *bm_path = g_build_filename(g_get_user_config_dir(), "gtk-3.0", "bookmarks", NULL);
    if (!g_file_test(bm_path, G_FILE_TEST_EXISTS)) {
        g_free(bm_path);
        bm_path = g_build_filename(g_get_home_dir(), ".gtk-bookmarks", NULL);
    }

    char *uri = g_filename_to_uri(path, NULL, NULL);
    if (!uri) {
        g_free(bm_path);
        return;
    }

    gboolean exists = is_path_in_gtk_bookmarks(path);

    if (!exists) {
        FILE *fp = fopen(bm_path, "a");
        if (fp) {
            fprintf(fp, "%s\n", uri);
            fclose(fp);
            set_status("Pinned to bookmarks: %s", path);
            load_bookmarks();
        }
    } else {
        set_status("Already pinned");
    }
    g_free(uri);
    g_free(bm_path);
}

static void unpin_path_from_bookmarks(const char *path) {
    if (!path) return;
    char *bm_path = g_build_filename(g_get_user_config_dir(), "gtk-3.0", "bookmarks", NULL);
    if (!g_file_test(bm_path, G_FILE_TEST_EXISTS)) {
        g_free(bm_path);
        bm_path = g_build_filename(g_get_home_dir(), ".gtk-bookmarks", NULL);
    }

    char *uri = g_filename_to_uri(path, NULL, NULL);
    char *content = NULL;
    if (g_file_get_contents(bm_path, &content, NULL, NULL)) {
        char **lines = g_strsplit(content, "\n", -1);
        FILE *fp = fopen(bm_path, "w");
        if (fp) {
            for (int i = 0; lines[i] != NULL; i++) {
                if (lines[i][0] == '\0') continue;
                char *space = strchr(lines[i], ' ');
                char *u = space ? g_strndup(lines[i], space - lines[i]) : g_strdup(lines[i]);
                if (uri && g_strcmp0(u, uri) != 0) {
                    fprintf(fp, "%s\n", lines[i]);
                }
                g_free(u);
            }
            fclose(fp);
        }
        g_strfreev(lines);
        g_free(content);
        set_status("Unpinned");
        load_bookmarks();
    }
    g_free(uri);
    g_free(bm_path);
}

static void empty_trash_fully(void) {

    GFile *trash_root = g_file_new_for_uri("trash:///");
    GFileEnumerator *en = g_file_enumerate_children(
        trash_root, G_FILE_ATTRIBUTE_STANDARD_NAME,
        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL
    );
    if (en) {
        GFileInfo *info;
        while ((info = g_file_enumerator_next_file(en, NULL, NULL)) != NULL) {
            GFile *child = g_file_get_child(trash_root, g_file_info_get_name(info));
            g_file_delete(child, NULL, NULL);
            g_object_unref(child);
            g_object_unref(info);
        }
        g_object_unref(en);
    }
    g_object_unref(trash_root);

    char *trash_files = get_local_trash_files_dir();
    char *trash_info = get_local_trash_info_dir();

    GFile *f_files = g_file_new_for_path(trash_files);
    GFile *f_info = g_file_new_for_path(trash_info);

    GError *err = NULL;
    delete_recursive(f_files, &err);
    g_clear_error(&err);
    delete_recursive(f_info, &err);
    g_clear_error(&err);

    g_mkdir_with_parents(trash_files, 0755);
    g_mkdir_with_parents(trash_info, 0755);

    g_object_unref(f_files);
    g_object_unref(f_info);
    g_free(trash_files);
    g_free(trash_info);

    set_status("Trash emptied");
    load_bookmarks();
    refresh_dir();
}

static void append_escaped_for_double_quotes(GString *out, const char *s) {
    for (const char *p = s; *p; p++) {
        if (*p == '\\' || *p == '"' || *p == '$' || *p == '`') {
            g_string_append_c(out, '\\');
        }
        g_string_append_c(out, *p);
    }
}

static void append_escaped_for_single_quotes(GString *out, const char *s) {
    for (const char *p = s; *p; p++) {
        if (*p == '\'') {
            g_string_append(out, "'\\''");
        } else {
            g_string_append_c(out, *p);
        }
    }
}

static char *build_custom_action_cmd(const char *cmd_template, const char *path) {
    GString *out = g_string_new(NULL);
    gboolean replaced = FALSE;
    char quote = 0;

    for (const char *p = cmd_template; *p; p++) {
        if (quote == 0 && *p == '\\' && p[1] != '\0') {
            g_string_append_c(out, *p++);
            g_string_append_c(out, *p);
            continue;
        }
        if (quote == 0 && (*p == '\'' || *p == '"')) {
            quote = *p;
            g_string_append_c(out, *p);
            continue;
        }
        if (quote != 0 && *p == quote) {
            if (quote == '"' && p > cmd_template && p[-1] == '\\') {
                g_string_append_c(out, *p);
            } else {
                quote = 0;
                g_string_append_c(out, *p);
            }
            continue;
        }
        if (*p == '%' && p[1] == '%') {
            g_string_append_c(out, '%');
            p++;
            continue;
        }
        if (*p == '%' && p[1] == 's') {
            replaced = TRUE;
            if (quote == '\'') {
                append_escaped_for_single_quotes(out, path);
            } else if (quote == '"') {
                append_escaped_for_double_quotes(out, path);
            } else {
                char *q_path = g_shell_quote(path);
                g_string_append(out, q_path);
                g_free(q_path);
            }
            p++;
            continue;
        }
        g_string_append_c(out, *p);
    }

    if (!replaced) {
        char *q_path = g_shell_quote(path);
        g_string_append_c(out, ' ');
        g_string_append(out, q_path);
        g_free(q_path);
    }
    return g_string_free(out, FALSE);
}

static void execute_custom_action(GtkMenuItem *item, gpointer data) {
    (void)item;
    char *cmd_template = (char *)data;
    GList *sel = get_selected_paths();
    if (!sel || !sel->data) {
        free_string_list(&sel);
        return;
    }
    char *path = sel->data;
    char *full_cmd = build_custom_action_cmd(cmd_template, path);

    char *argv[] = { "/bin/sh", "-c", full_cmd, NULL };
    GError *err = NULL;
    if (!g_spawn_async(app.current_dir, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &err)) {
        set_status("Action error: %s", err ? err->message : "");
        if (err) g_error_free(err);
    } else {
        set_status("Executed custom action");
    }

    g_free(full_cmd);
    free_string_list(&sel);
}

static void on_menu_compress_zip(GtkMenuItem *item, gpointer data) {
    (void)item; (void)data;
    GList *sel = get_selected_paths();
    if (!sel) return;
    char *archive_name = prompt_text("Compress to ZIP", "Archive name (.zip):", "archive.zip");
    if (!archive_name) {
        free_string_list(&sel);
        return;
    }
    GString *cmd = g_string_new("zip -r ");
    char *q_name = g_shell_quote(archive_name);
    g_string_append(cmd, q_name);
    g_free(q_name);

    for (GList *l = sel; l != NULL; l = l->next) {
        char *base = g_path_get_basename((char *)l->data);
        if (base) {
            g_string_append(cmd, " ");
            char *q_path = g_shell_quote(base);
            g_string_append(cmd, q_path);
            g_free(q_path);
            g_free(base);
        }
    }
    run_command_with_progress("Compressing to ZIP...", cmd->str, "Archive operation completed");
    g_string_free(cmd, TRUE);
    g_free(archive_name);
    free_string_list(&sel);
}

static void on_menu_compress_tar(GtkMenuItem *item, gpointer data) {
    (void)item; (void)data;
    GList *sel = get_selected_paths();
    if (!sel) return;
    char *archive_name = prompt_text("Compress to TAR.GZ", "Archive name (.tar.gz):", "archive.tar.gz");
    if (!archive_name) {
        free_string_list(&sel);
        return;
    }
    GString *cmd = g_string_new("tar -czf ");
    char *q_name = g_shell_quote(archive_name);
    g_string_append(cmd, q_name);
    g_free(q_name);

    for (GList *l = sel; l != NULL; l = l->next) {
        char *base = g_path_get_basename((char *)l->data);
        if (base) {
            g_string_append(cmd, " ");
            char *q_path = g_shell_quote(base);
            g_string_append(cmd, q_path);
            g_free(q_path);
            g_free(base);
        }
    }
    run_command_with_progress("Compressing to TAR.GZ...", cmd->str, "Archive operation completed");
    g_string_free(cmd, TRUE);
    g_free(archive_name);
    free_string_list(&sel);
}

static void on_menu_compress_7z(GtkMenuItem *item, gpointer data) {
    (void)item; (void)data;
    GList *sel = get_selected_paths();
    if (!sel) return;
    char *archive_name = prompt_text("Compress to 7Z", "Archive name (.7z):", "archive.7z");
    if (!archive_name) {
        free_string_list(&sel);
        return;
    }
    GString *cmd = g_string_new("7z a ");
    char *q_name = g_shell_quote(archive_name);
    g_string_append(cmd, q_name);
    g_free(q_name);

    for (GList *l = sel; l != NULL; l = l->next) {
        char *base = g_path_get_basename((char *)l->data);
        if (base) {
            g_string_append(cmd, " ");
            char *q_path = g_shell_quote(base);
            g_string_append(cmd, q_path);
            g_free(q_path);
            g_free(base);
        }
    }
    run_command_with_progress("Compressing to 7Z...", cmd->str, "Archive operation completed");
    g_string_free(cmd, TRUE);
    g_free(archive_name);
    free_string_list(&sel);
}

static void on_menu_extract_archive(GtkMenuItem *item, gpointer data) {
    (void)item; (void)data;
    GList *sel = get_selected_paths();
    if (!sel || !sel->data) {
        free_string_list(&sel);
        return;
    }
    char *path = sel->data;
    const char *ext = strrchr(path, '.');
    char *cmd = NULL;
    char *q_path = g_shell_quote(path);

    if (ext && g_ascii_strcasecmp(ext, ".zip") == 0) {
        cmd = g_strdup_printf("unzip %s", q_path);
    } else if (ext && g_ascii_strcasecmp(ext, ".7z") == 0) {
        cmd = g_strdup_printf("7z x %s", q_path);
    } else if (ext && g_ascii_strcasecmp(ext, ".rar") == 0) {
        cmd = g_strdup_printf("unrar x %s", q_path);
    } else {
        cmd = g_strdup_printf("tar -xf %s", q_path);
    }
    g_free(q_path);

    run_command_with_progress("Extracting Archive...", cmd, "Archive extraction completed");
    g_free(cmd);
    free_string_list(&sel);
}

static void on_menu_restore_from_trash(GtkMenuItem *item, gpointer data) {
    (void)item; (void)data;
    GList *sel = get_selected_paths();
    if (!sel) return;
    int count = 0;
    for (GList *l = sel; l != NULL; l = l->next) {
        char *trash_file_path = l->data;
        char *orig_path = get_orig_path_from_trash_info(trash_file_path);
        if (!orig_path) {
            set_status("Cannot restore: original path unknown");
            continue;
        }

        char *parent_dir = g_path_get_dirname(orig_path);
        if (parent_dir) {
            g_mkdir_with_parents(parent_dir, 0755);
            g_free(parent_dir);
        }

        GFileCopyFlags copy_flags = G_FILE_COPY_NONE;
        if (g_file_test(orig_path, G_FILE_TEST_EXISTS)) {
            char *base = g_path_get_basename(orig_path);
            GtkWidget *dlg = gtk_message_dialog_new(
                GTK_WINDOW(app.window),
                GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                GTK_MESSAGE_QUESTION,
                GTK_BUTTONS_NONE,
                "Destination already exists: %s", base ? base : orig_path
            );
            gtk_message_dialog_format_secondary_text(
                GTK_MESSAGE_DIALOG(dlg),
                "Do you want to overwrite the existing item or skip restoring it?"
            );
            gtk_dialog_add_button(GTK_DIALOG(dlg), "Skip", GTK_RESPONSE_NO);
            gtk_dialog_add_button(GTK_DIALOG(dlg), "Overwrite", GTK_RESPONSE_YES);
            int resp = gtk_dialog_run(GTK_DIALOG(dlg));
            gtk_widget_destroy(dlg);
            g_free(base);

            if (resp != GTK_RESPONSE_YES) {
                g_free(orig_path);
                continue;
            }
            copy_flags = G_FILE_COPY_OVERWRITE;
        }

        GFile *f_trash = make_gfile(trash_file_path);
        GFile *f_orig = g_file_new_for_path(orig_path);
        GError *err = NULL;
        if (g_file_move(f_trash, f_orig, copy_flags, NULL, NULL, NULL, &err)) {
            if (!g_str_has_prefix(trash_file_path, "trash:///")) {
                char *base = g_path_get_basename(trash_file_path);
                char *info_name = g_strconcat(base ? base : "", ".trashinfo", NULL);
                char *info_dir = get_local_trash_info_dir();
                char *info_path = g_build_filename(info_dir, info_name, NULL);
                unlink(info_path);
                g_free(base);
                g_free(info_name);
                g_free(info_dir);
                g_free(info_path);
            }
            push_undo(UNDO_RESTORE, trash_file_path, orig_path);
            count++;
        } else {
            set_status("Restore error: %s", err ? err->message : "");
            if (err) g_error_free(err);
        }
        g_object_unref(f_trash);
        g_object_unref(f_orig);
        g_free(orig_path);
    }
    free_string_list(&sel);
    load_bookmarks();
    refresh_dir();
    if (count > 0) set_status("Restored items: %d", count);
}

static void on_menu_delete_permanently(GtkMenuItem *item, gpointer data) {
    (void)item; (void)data;
    GList *sel = get_selected_paths();
    if (!sel) return;
    int count = 0;
    for (GList *l = sel; l != NULL; l = l->next) {
        char *trash_file_path = l->data;
        GFile *f_trash = make_gfile(trash_file_path);
        GError *err = NULL;
        if (delete_recursive(f_trash, &err)) {
            if (!g_str_has_prefix(trash_file_path, "trash:///")) {
                char *base = g_path_get_basename(trash_file_path);
                char *info_name = g_strconcat(base ? base : "", ".trashinfo", NULL);
                char *info_dir = get_local_trash_info_dir();
                char *info_path = g_build_filename(info_dir, info_name, NULL);
                unlink(info_path);
                g_free(base);
                g_free(info_name);
                g_free(info_dir);
                g_free(info_path);
            }
            count++;
        } else {
            set_status("Deletion error: %s", err ? err->message : "");
            if (err) g_error_free(err);
        }
        if (f_trash) g_object_unref(f_trash);
    }
    free_string_list(&sel);
    load_bookmarks();
    refresh_dir();
    if (count > 0) set_status("Deleted permanently: %d items", count);
}

static void on_menu_set_default_app(GtkMenuItem *item, gpointer data) {
    (void)item; (void)data;
    GList *sel = get_selected_paths();
    if (!sel || !sel->data) {
        free_string_list(&sel);
        return;
    }
    char *path = sel->data;
    GFile *file = g_file_new_for_path(path);
    GFileInfo *info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE, G_FILE_QUERY_INFO_NONE, NULL, NULL);
    if (info) {
        const char *ct = g_file_info_get_content_type(info);
        if (ct) {
            GList *apps = g_app_info_get_all_for_type(ct);
            if (apps) {
                GtkWidget *dlg = gtk_dialog_new();
                gtk_window_set_transient_for(GTK_WINDOW(dlg), GTK_WINDOW(app.window));
                gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
                gtk_window_set_destroy_with_parent(GTK_WINDOW(dlg), TRUE);
                gtk_window_set_title(GTK_WINDOW(dlg), "Set Default Application");
                gtk_window_set_default_size(GTK_WINDOW(dlg), 350, 250);

                GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
                gtk_container_set_border_width(GTK_CONTAINER(content), 12);

                GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
                gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
                GtkWidget *list_box = gtk_list_box_new();
                gtk_container_add(GTK_CONTAINER(scroll), list_box);
                gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 0);

                for (GList *l = apps; l != NULL; l = l->next) {
                    GAppInfo *appinfo = G_APP_INFO(l->data);
                    GtkWidget *row_lbl = gtk_label_new(g_app_info_get_name(appinfo));
                    gtk_widget_set_halign(row_lbl, GTK_ALIGN_START);
                    GtkWidget *row = gtk_list_box_row_new();
                    gtk_container_add(GTK_CONTAINER(row), row_lbl);
                    g_object_set_data(G_OBJECT(row), "appinfo", appinfo);
                    gtk_container_add(GTK_CONTAINER(list_box), row);
                }

                GtkWidget *btn_box = gtk_button_box_new(GTK_ORIENTATION_HORIZONTAL);
                gtk_button_box_set_layout(GTK_BUTTON_BOX(btn_box), GTK_BUTTONBOX_END);
                GtkWidget *btn_cancel = gtk_button_new_with_label("Cancel");
                GtkWidget *btn_select = gtk_button_new_with_label("Select");
                gtk_container_add(GTK_CONTAINER(btn_box), btn_cancel);
                gtk_container_add(GTK_CONTAINER(btn_box), btn_select);
                gtk_box_pack_start(GTK_BOX(content), btn_box, FALSE, FALSE, 0);

                g_signal_connect_swapped(btn_cancel, "clicked", G_CALLBACK(gtk_widget_destroy), dlg);
                g_signal_connect_swapped(btn_select, "clicked", G_CALLBACK(gtk_window_close), dlg);

                gtk_widget_show_all(dlg);
                if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
                    GtkListBoxRow *selected_row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list_box));
                    if (selected_row) {
                        GAppInfo *chosen = g_object_get_data(G_OBJECT(selected_row), "appinfo");
                        GError *err = NULL;
                        if (g_app_info_set_as_default_for_type(chosen, ct, &err)) {
                            set_status("Default app updated for %s", ct);
                        } else {
                            set_status("Error setting default app: %s", err ? err->message : "");
                            if (err) g_error_free(err);
                        }
                    }
                }
                gtk_widget_destroy(dlg);
                g_list_free_full(apps, g_object_unref);
            } else {
                set_status("No applications found for type %s", ct);
            }
        }
        g_object_unref(info);
    }
    g_object_unref(file);
    free_string_list(&sel);
}

typedef struct {
    gint ref_count;
    char *path;
    GtkWidget *size_label;
    guint64 total_size;
    guint64 file_count;
    guint64 dir_count;
    GCancellable *cancellable;
    gboolean closed;
} DirSizeTask;

static void dir_size_task_unref(DirSizeTask *task) {
    if (!task) return;
    if (g_atomic_int_dec_and_test(&task->ref_count)) {
        if (task->cancellable) g_object_unref(task->cancellable);
        g_free(task->path);
        g_free(task);
    }
}

static void calculate_dir_size_recursive(const char *dir_path, DirSizeTask *task) {
    if (g_cancellable_is_cancelled(task->cancellable)) return;

    DIR *dir = opendir(dir_path);
    if (!dir) return;
    int dfd = dirfd(dir);

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (g_cancellable_is_cancelled(task->cancellable)) break;
        const char *name = ent->d_name;
        if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) continue;

        struct stat st;
        if (fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
            if (S_ISDIR(st.st_mode)) {
                task->dir_count++;
                char *full_path = g_build_filename(dir_path, name, NULL);
                calculate_dir_size_recursive(full_path, task);
                g_free(full_path);
            } else if (S_ISREG(st.st_mode)) {
                task->file_count++;
                task->total_size += (guint64)st.st_size;
            }
        }
    }
    closedir(dir);
}

static gboolean update_size_label_idle(gpointer user_data) {
    DirSizeTask *task = user_data;
    if (!app.is_quitting && !task->closed &&
        !g_cancellable_is_cancelled(task->cancellable) &&
        task->size_label && GTK_IS_WIDGET(task->size_label)) {
        char *sz_str = format_size(task->total_size, FALSE);
        char buf[256];
        snprintf(buf, sizeof(buf), "%s (%llu bytes, %llu files, %llu folders)",
                 sz_str, (unsigned long long)task->total_size,
                 (unsigned long long)task->file_count,
                 (unsigned long long)task->dir_count);
        gtk_label_set_text(GTK_LABEL(task->size_label), buf);
        g_free(sz_str);
    }
    dir_size_task_unref(task);
    return G_SOURCE_REMOVE;
}

static gpointer dir_size_worker(gpointer data) {
    DirSizeTask *task = data;
    calculate_dir_size_recursive(task->path, task);
    g_idle_add(update_size_label_idle, task);
    return NULL;
}

static void open_file_properties_dialog(const char *path) {
    if (!path) return;

    gboolean is_trash_uri = g_str_has_prefix(path, "trash:///");
    struct stat st = {0};
    gboolean has_stat = FALSE;
    gboolean is_dir = FALSE;
    goffset file_size = 0;
    gint64 mtime_sec = 0;
    char *display_name = NULL;
    char *orig_path = NULL;
    char *del_date = NULL;

    if (is_trash_uri) {
        GFile *f = g_file_new_for_uri(path);
        GFileInfo *fi = g_file_query_info(
            f,
            G_FILE_ATTRIBUTE_STANDARD_DISPLAY_NAME ","
            G_FILE_ATTRIBUTE_STANDARD_TYPE ","
            G_FILE_ATTRIBUTE_STANDARD_SIZE ","
            G_FILE_ATTRIBUTE_TIME_MODIFIED ","
            G_FILE_ATTRIBUTE_TRASH_ORIG_PATH ","
            G_FILE_ATTRIBUTE_TRASH_DELETION_DATE,
            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL
        );
        if (!fi) {
            g_object_unref(f);
            set_status("Cannot inspect trash item");
            return;
        }
        display_name = g_strdup(g_file_info_get_display_name(fi));
        is_dir = (g_file_info_get_file_type(fi) == G_FILE_TYPE_DIRECTORY);
        file_size = g_file_info_get_size(fi);
        mtime_sec = (gint64)g_file_info_get_attribute_uint64(fi, G_FILE_ATTRIBUTE_TIME_MODIFIED);
        const char *bstr = g_file_info_get_attribute_byte_string(fi, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH);
        if (bstr) orig_path = g_strdup(bstr);
        GDateTime *dt = g_file_info_get_deletion_date(fi);
        if (dt) {
            del_date = g_date_time_format(dt, "%Y-%m-%d %H:%M:%S");
            g_date_time_unref(dt);
        }
        g_object_unref(fi);
        g_object_unref(f);
    } else {
        if (lstat(path, &st) != 0) {
            set_status("Cannot stat file: %s", strerror(errno));
            return;
        }
        has_stat = TRUE;
        is_dir = S_ISDIR(st.st_mode);
        file_size = st.st_size;
        mtime_sec = st.st_mtime;
        display_name = g_path_get_basename(path);
        if (is_in_trash()) {
            orig_path = get_orig_path_from_trash_info(path);
        }
    }

    GtkWidget *dlg = gtk_dialog_new_with_buttons(
        "File Properties", GTK_WINDOW(app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "Close", GTK_RESPONSE_CLOSE, NULL);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(content), 14);
    gtk_box_set_spacing(GTK_BOX(content), 10);

    GtkWidget *hbox_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GdkPixbuf *pix = get_cached_icon_by_ext(is_dir, display_name, 48);
    GtkWidget *img = gtk_image_new_from_pixbuf(pix);
    if (pix) g_object_unref(pix);

    GtkWidget *lbl_name = gtk_label_new(display_name ? display_name : path);
    PangoAttrList *attrs = pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    gtk_label_set_attributes(GTK_LABEL(lbl_name), attrs);
    pango_attr_list_unref(attrs);
    gtk_widget_set_halign(lbl_name, GTK_ALIGN_START);
    gtk_label_set_ellipsize(GTK_LABEL(lbl_name), PANGO_ELLIPSIZE_MIDDLE);

    gtk_box_pack_start(GTK_BOX(hbox_top), img, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hbox_top), lbl_name, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(content), hbox_top, FALSE, FALSE, 0);

    GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(content), sep, FALSE, FALSE, 4);

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);

    int row = 0;
    GtkWidget *size_val_lbl = NULL;

    #define ADD_INFO_ROW(k_text, v_text, is_size_row) do { \
        GtkWidget *k_lbl = gtk_label_new(k_text); \
        gtk_widget_set_halign(k_lbl, GTK_ALIGN_START); \
        PangoAttrList *k_attrs = pango_attr_list_new(); \
        pango_attr_list_insert(k_attrs, pango_attr_weight_new(PANGO_WEIGHT_SEMIBOLD)); \
        gtk_label_set_attributes(GTK_LABEL(k_lbl), k_attrs); \
        pango_attr_list_unref(k_attrs); \
        GtkWidget *v_lbl = gtk_label_new(v_text); \
        gtk_widget_set_halign(v_lbl, GTK_ALIGN_START); \
        gtk_label_set_selectable(GTK_LABEL(v_lbl), TRUE); \
        if (is_size_row) size_val_lbl = v_lbl; \
        gtk_grid_attach(GTK_GRID(grid), k_lbl, 0, row, 1, 1); \
        gtk_grid_attach(GTK_GRID(grid), v_lbl, 1, row, 1, 1); \
        row++; \
    } while(0)

    ADD_INFO_ROW("Path:", path, FALSE);
    if (orig_path) {
        ADD_INFO_ROW("Original Path:", orig_path, FALSE);
    }
    if (del_date) {
        ADD_INFO_ROW("Deleted:", del_date, FALSE);
    }

    char type_buf[64];
    if (is_dir) strcpy(type_buf, "Directory");
    else if (has_stat && S_ISLNK(st.st_mode)) strcpy(type_buf, "Symbolic Link");
    else strcpy(type_buf, "Regular File");
    ADD_INFO_ROW("Type:", type_buf, FALSE);

    DirSizeTask *prop_size_task = NULL;
    if (is_dir && !is_trash_uri) {
        ADD_INFO_ROW("Size:", "Calculating...", TRUE);
        prop_size_task = g_new0(DirSizeTask, 1);
        prop_size_task->ref_count = 2;
        prop_size_task->path = g_strdup(path);
        prop_size_task->size_label = size_val_lbl;
        prop_size_task->cancellable = g_cancellable_new();
        GThread *dt = g_thread_new("dir-size-scanner", dir_size_worker, prop_size_task);
        if (dt) g_thread_unref(dt);
    } else {
        char *sz_str = format_size(file_size, FALSE);
        char sz_detailed[128];
        snprintf(sz_detailed, sizeof(sz_detailed), "%s (%lld bytes)", sz_str, (long long)file_size);
        ADD_INFO_ROW("Size:", sz_detailed, FALSE);
        g_free(sz_str);
    }

    if (mtime_sec > 0) {
        char time_buf[128];
        time_t mt = (time_t)mtime_sec;
        struct tm *timeinfo = localtime(&mt);
        if (timeinfo) {
            strftime(time_buf, sizeof(time_buf), "%Y-%m-%d %H:%M:%S", timeinfo);
            ADD_INFO_ROW("Modified:", time_buf, FALSE);
        }
    }

    if (has_stat) {
        char uid_buf[32], gid_buf[32];
        snprintf(uid_buf, sizeof(uid_buf), "%d", st.st_uid);
        snprintf(gid_buf, sizeof(gid_buf), "%d", st.st_gid);
        char owner_str[128];
        snprintf(owner_str, sizeof(owner_str), "UID: %s, GID: %s", uid_buf, gid_buf);
        ADD_INFO_ROW("Owner/Group:", owner_str, FALSE);
    }

    #undef ADD_INFO_ROW

    gtk_box_pack_start(GTK_BOX(content), grid, FALSE, FALSE, 0);

    gtk_widget_show_all(dlg);
    gtk_dialog_run(GTK_DIALOG(dlg));
    if (prop_size_task) {
        prop_size_task->closed = TRUE;
        prop_size_task->size_label = NULL;
        g_cancellable_cancel(prop_size_task->cancellable);
        dir_size_task_unref(prop_size_task);
    }
    gtk_widget_destroy(dlg);
    g_free(display_name);
    g_free(orig_path);
    g_free(del_date);
}

static void on_menu_properties(GtkMenuItem *item, gpointer data) {
    (void)item; (void)data;
    GList *sel = get_selected_paths();
    if (!sel || !sel->data) {
        free_string_list(&sel);
        return;
    }
    open_file_properties_dialog((const char *)sel->data);
    free_string_list(&sel);
}

typedef struct {
    GtkWidget *dialog;
    GtkWidget *status_label;
    GtkWidget *progress_bar;
    GCancellable *cancellable;
    pthread_mutex_t lock;
    char *current_file_text;
    gboolean done;
    gboolean cancelled;
    int success_count;
    int perm_deleted_count;
    char *error_message;
    GList *undo_pairs;
} TrashOpProgressCtx;

typedef struct {
    GList *paths;
    TrashOpProgressCtx *pctx;
} TrashOpWorkerArgs;

static gpointer trash_op_worker_thread(gpointer data) {
    TrashOpWorkerArgs *args = data;
    TrashOpProgressCtx *pctx = args->pctx;

    for (GList *l = args->paths; l != NULL; l = l->next) {
        if (g_cancellable_is_cancelled(pctx->cancellable)) {
            pctx->cancelled = TRUE;
            break;
        }
        const char *path = l->data;
        if (!path) continue;

        char *base = g_path_get_basename(path);
        pthread_mutex_lock(&pctx->lock);
        g_free(pctx->current_file_text);
        pctx->current_file_text = g_strdup_printf("Deleting: %s", base ? base : path);
        pthread_mutex_unlock(&pctx->lock);
        g_free(base);

        GFile *f = g_file_new_for_path(path);
        GError *err = NULL;
        if (g_file_trash(f, pctx->cancellable, &err)) {
            char *in_trash_path = find_latest_in_trash(path);
            if (in_trash_path) {
                UndoOp *u = g_new0(UndoOp, 1);
                u->type = UNDO_TRASH;
                u->src = in_trash_path;
                u->dst = g_strdup(path);
                pctx->undo_pairs = g_list_prepend(pctx->undo_pairs, u);
            }
            pctx->success_count++;
        } else if (!g_cancellable_is_cancelled(pctx->cancellable)) {
            if (err) g_error_free(err);
            err = NULL;
            if (delete_recursive_cancellable(f, pctx->cancellable, &err)) {
                pctx->success_count++;
                pctx->perm_deleted_count++;
            } else if (!g_cancellable_is_cancelled(pctx->cancellable) && err && !pctx->error_message) {
                pctx->error_message = g_strdup(err->message);
            }
            if (err) g_error_free(err);
        } else {
            if (err) g_error_free(err);
        }
        g_object_unref(f);
    }

    pctx->done = TRUE;
    free_string_list(&args->paths);
    g_free(args);
    return NULL;
}

static void on_trash_op_cancel_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    TrashOpProgressCtx *pctx = user_data;
    if (pctx && pctx->cancellable) {
        pctx->cancelled = TRUE;
        g_cancellable_cancel(pctx->cancellable);
        if (pctx->status_label && GTK_IS_LABEL(pctx->status_label)) {
            gtk_label_set_text(GTK_LABEL(pctx->status_label), "Cancelling...");
        }
    }
}

static gboolean on_trash_op_delete_event(GtkWidget *w, GdkEvent *ev, gpointer user_data) {
    (void)w; (void)ev;
    on_trash_op_cancel_clicked(NULL, user_data);
    return TRUE;
}

static gboolean on_trash_op_progress_tick(gpointer user_data) {
    TrashOpProgressCtx *pctx = user_data;
    if (!pctx) return G_SOURCE_REMOVE;

    if (pctx->progress_bar && GTK_IS_PROGRESS_BAR(pctx->progress_bar)) {
        gtk_progress_bar_pulse(GTK_PROGRESS_BAR(pctx->progress_bar));
    }

    pthread_mutex_lock(&pctx->lock);
    if (pctx->current_file_text && pctx->status_label && GTK_IS_LABEL(pctx->status_label)) {
        gtk_label_set_text(GTK_LABEL(pctx->status_label), pctx->current_file_text);
    }
    pthread_mutex_unlock(&pctx->lock);

    if (pctx->done) {
        if (pctx->dialog && GTK_IS_WIDGET(pctx->dialog)) {
            gtk_widget_destroy(pctx->dialog);
            pctx->dialog = NULL;
        }

        for (GList *l = g_list_reverse(pctx->undo_pairs); l != NULL; l = l->next) {
            app.undo_stack = g_list_prepend(app.undo_stack, l->data);
        }
        g_list_free(pctx->undo_pairs);

        if (!app.is_quitting) {
            load_bookmarks();
            refresh_dir();
            if (pctx->error_message) {
                set_status("Deletion error: %s", pctx->error_message);
            } else if (pctx->cancelled) {
                set_status("Trash cancelled (%d items deleted)", pctx->success_count);
            } else if (pctx->perm_deleted_count > 0) {
                set_status("Moved to trash / deleted permanently: %d items", pctx->success_count);
            } else if (pctx->success_count > 0) {
                set_status("Moved to trash: %d items", pctx->success_count);
            }
        }

        pthread_mutex_destroy(&pctx->lock);
        if (pctx->cancellable) g_object_unref(pctx->cancellable);
        g_free(pctx->current_file_text);
        g_free(pctx->error_message);
        g_free(pctx);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void start_trash_operations_with_progress(GList *paths) {
    if (!paths) return;

    GtkWidget *dlg = gtk_dialog_new();
    gtk_window_set_transient_for(GTK_WINDOW(dlg), GTK_WINDOW(app.window));
    gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_title(GTK_WINDOW(dlg), "Moving to Trash...");
    gtk_window_set_default_size(GTK_WINDOW(dlg), 380, 120);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(content), 16);
    gtk_box_set_spacing(GTK_BOX(content), 12);

    GtkWidget *lbl = gtk_label_new("Preparing...");
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_MIDDLE);

    GtkWidget *pbar = gtk_progress_bar_new();
    GtkWidget *cancel_btn = gtk_button_new_with_label("Cancel");
    gtk_widget_set_halign(cancel_btn, GTK_ALIGN_END);

    gtk_box_pack_start(GTK_BOX(content), lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), pbar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), cancel_btn, FALSE, FALSE, 0);
    gtk_widget_show_all(dlg);

    TrashOpProgressCtx *pctx = g_new0(TrashOpProgressCtx, 1);
    pctx->dialog = dlg;
    pctx->status_label = lbl;
    pctx->progress_bar = pbar;
    pctx->cancellable = g_cancellable_new();
    pthread_mutex_init(&pctx->lock, NULL);
    pctx->current_file_text = g_strdup("Preparing...");

    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_trash_op_cancel_clicked), pctx);
    g_signal_connect(dlg, "delete-event", G_CALLBACK(on_trash_op_delete_event), pctx);

    TrashOpWorkerArgs *args = g_new0(TrashOpWorkerArgs, 1);
    args->paths = paths;
    args->pctx = pctx;

    GThread *t = g_thread_new("trash-op-worker", trash_op_worker_thread, args);
    if (t) g_thread_unref(t);
    g_timeout_add(100, on_trash_op_progress_tick, pctx);
}

static void execute_action(ActionId act) {
    gboolean in_trash = is_in_trash();

    switch (act) {
        case ACT_OPEN:
            open_currently_selected();
            if (app.search_query[0] != '\0') {
                app.search_query[0] = '\0';
                populate_view_from_entries();
            }
            break;
        case ACT_NEW_FILE: {
            if (in_trash) { set_status("Cannot create files in Trash"); break; }
            char *name = prompt_text("New File", "File name:", NULL);
            if (!name) break;
            char *full = g_build_filename(app.current_dir, name, NULL);
            FILE *fp = fopen(full, "wx");
            if (fp) {
                fclose(fp);
                push_undo(UNDO_CREATE, NULL, full);
                set_status("Created file: %s", name);
            } else {
                set_status("Creation error: %s", strerror(errno));
            }
            g_free(full);
            g_free(name);
            break;
        }
        case ACT_PIN_CURRENT:
            if (app.current_dir && !in_trash) {
                pin_path_to_bookmarks(app.current_dir);
            }
            break;
        case ACT_NEW_DIR: {
            if (in_trash) { set_status("Cannot create directories in Trash"); break; }
            char *name = prompt_text("New Directory", "Directory name:", NULL);
            if (!name) break;
            char *full = g_build_filename(app.current_dir, name, NULL);
            if (mkdir(full, 0755) == 0) {
                push_undo(UNDO_CREATE, NULL, full);
                set_status("Created directory: %s", name);
            } else {
                set_status("Creation error: %s", strerror(errno));
            }
            g_free(full);
            g_free(name);
            break;
        }
        case ACT_RENAME: {
            if (in_trash) { set_status("Cannot rename items in Trash"); break; }
            GList *sel = get_selected_paths();
            if (!sel || !sel->data) {
                free_string_list(&sel);
                break;
            }
            char *old_path = sel->data;
            char *old_name = g_path_get_basename(old_path);
            char *new_name = prompt_text("Rename", "New name:", old_name);
            if (new_name && g_strcmp0(old_name, new_name) != 0) {
                char *new_path = g_build_filename(app.current_dir, new_name, NULL);
                if (rename(old_path, new_path) == 0) {
                    push_undo(UNDO_RENAME, old_path, new_path);
                    set_status("Renamed to %s", new_name);
                } else {
                    set_status("Error: %s", strerror(errno));
                }
                g_free(new_path);
            }
            g_free(new_name);
            g_free(old_name);
            free_string_list(&sel);
            break;
        }
        case ACT_TRASH: {
            if (in_trash) {
                on_menu_delete_permanently(NULL, NULL);
                break;
            }
            GList *sel = get_selected_paths();
            if (!sel) break;
            start_trash_operations_with_progress(sel);
            break;
        }
        case ACT_COPY:
        case ACT_CUT: {
            if (in_trash) { set_status("Use Restore to move items out of Trash"); break; }
            GList *sel = get_selected_paths();
            if (!sel) break;
            free_string_list(&app.clipboard_paths);
            app.clipboard_paths = sel;
            app.clipboard_is_cut = (act == ACT_CUT);

            GtkClipboard *clip = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
            static GtkTargetEntry targets[] = {
                { (gchar *)"text/uri-list", 0, 0 },
                { (gchar *)"UTF8_STRING", 0, 1 },
                { (gchar *)"STRING", 0, 1 }
            };

            gtk_clipboard_set_with_data(clip, targets, 3, clipboard_get_func, clipboard_clear_func, NULL);

            set_status("%s: %d items", app.clipboard_is_cut ? "Cut" : "Copied",
                       g_list_length(app.clipboard_paths));
            break;
        }
        case ACT_PASTE: {
            if (in_trash) { set_status("Cannot paste into Trash"); break; }
            GList *paths_to_paste = app.clipboard_paths;
            gboolean is_cut = app.clipboard_is_cut;
            gboolean from_internal_clip = (paths_to_paste != NULL);

            if (!paths_to_paste) {
                paths_to_paste = get_clipboard_paths_from_system();
                is_cut = FALSE;
            }

            if (!paths_to_paste) {
                set_status("Nothing to paste");
                break;
            }

            if (from_internal_clip) {
                app.clipboard_paths = NULL;
                app.clipboard_is_cut = FALSE;
            }

            start_file_operations_with_progress(paths_to_paste, app.current_dir, is_cut, NULL, 0, FALSE);
            break;
        }
        case ACT_UNDO:
            perform_undo();
            break;
        case ACT_TERM: {
            if (in_trash) { set_status("Cannot open terminal in Trash"); break; }
            char *argv[] = { "/bin/sh", "-c", app.terminal_cmd, NULL };
            GError *err = NULL;
            if (!g_spawn_async(app.current_dir, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &err)) {
                set_status("Terminal error: %s", err ? err->message : "");
                if (err) g_error_free(err);
            }
            break;
        }
        case ACT_UP: {
            if (in_trash) {
                if (app.history_back) go_back();
                else navigate_to(g_get_home_dir(), TRUE);
                break;
            }
            char *parent = g_path_get_dirname(app.current_dir);
            if (g_strcmp0(parent, app.current_dir) != 0) {
                navigate_to(parent, TRUE);
            }
            g_free(parent);
            break;
        }
        case ACT_HOME: {
            const char *home = g_get_home_dir();
            if (home && *home) {
                navigate_to(home, TRUE);
            }
            break;
        }
        case ACT_BACK:
            go_back();
            break;
        case ACT_FORWARD:
            go_forward();
            break;
        case ACT_REFRESH:
            refresh_dir();
            break;
        case ACT_HIDDEN:
            app.show_hidden = !app.show_hidden;
            save_config();
            refresh_dir();
            break;
        case ACT_FOCUS_PATH:
            gtk_widget_grab_focus(app.path_entry);
            gtk_editable_select_region(GTK_EDITABLE(app.path_entry), 0, -1);
            break;
        case ACT_SEARCH_BROOT:
            open_broot_search_dialog();
            break;
        case ACT_SEARCH_CONTENT:
            open_ripgrep_search_dialog();
            break;
        case ACT_DISK_USAGE:
            open_disk_usage_dialog();
            break;
        case ACT_SETTINGS:
            open_settings_dialog();
            break;
        case ACT_CUSTOM_MENU_CFG:
            open_custom_actions_dialog();
            break;
        case ACT_VIEW_LIST:
            switch_view_mode(VIEW_MODE_LIST);
            break;
        case ACT_VIEW_ICONS:
            switch_view_mode(VIEW_MODE_ICONS);
            break;
        case ACT_SORT_NAME:
            set_sort_mode(app.sort_mode == SORT_NAME_ASC ? SORT_NAME_DESC : SORT_NAME_ASC);
            break;
        case ACT_SORT_SIZE:
            set_sort_mode(SORT_SIZE);
            break;
        case ACT_SORT_TIME:
            set_sort_mode(SORT_TIME);
            break;
        default:
            break;
    }
}

static void on_menu_new_file(GtkMenuItem *item, gpointer data) { (void)item; (void)data; execute_action(ACT_NEW_FILE); }
static void on_menu_new_dir(GtkMenuItem *item, gpointer data)  { (void)item; (void)data; execute_action(ACT_NEW_DIR); }
static void on_menu_paste(GtkMenuItem *item, gpointer data)    { (void)item; (void)data; execute_action(ACT_PASTE); }
static void on_menu_refresh(GtkMenuItem *item, gpointer data)  { (void)item; (void)data; execute_action(ACT_REFRESH); }
static void on_menu_term(GtkMenuItem *item, gpointer data)     { (void)item; (void)data; execute_action(ACT_TERM); }
static void on_menu_settings(GtkMenuItem *item, gpointer data) { (void)item; (void)data; execute_action(ACT_SETTINGS); }
static void on_menu_view_list(GtkMenuItem *item, gpointer data)  { (void)item; (void)data; execute_action(ACT_VIEW_LIST); }
static void on_menu_view_icons(GtkMenuItem *item, gpointer data) { (void)item; (void)data; execute_action(ACT_VIEW_ICONS); }
static void on_menu_sort_name(GtkMenuItem *item, gpointer data) { (void)item; (void)data; execute_action(ACT_SORT_NAME); }
static void on_menu_sort_size(GtkMenuItem *item, gpointer data) { (void)item; (void)data; execute_action(ACT_SORT_SIZE); }
static void on_menu_sort_time(GtkMenuItem *item, gpointer data) { (void)item; (void)data; execute_action(ACT_SORT_TIME); }
static void on_menu_empty_trash(GtkMenuItem *item, gpointer data) { (void)item; (void)data; empty_trash_fully(); }

static void on_menu_open(GtkMenuItem *item, gpointer data) {
    (void)item; (void)data;
    open_currently_selected();
}

static void on_menu_pin_folder(GtkMenuItem *item, gpointer data) {
    (void)item; (void)data;
    GList *sel = get_selected_paths();
    if (sel && sel->data) {
        pin_path_to_bookmarks((const char *)sel->data);
    }
    free_string_list(&sel);
}

static void on_menu_rename(GtkMenuItem *item, gpointer data) { (void)item; (void)data; execute_action(ACT_RENAME); }
static void on_menu_copy(GtkMenuItem *item, gpointer data)   { (void)item; (void)data; execute_action(ACT_COPY); }
static void on_menu_cut(GtkMenuItem *item, gpointer data)    { (void)item; (void)data; execute_action(ACT_CUT); }
static void on_menu_trash(GtkMenuItem *item, gpointer data)  { (void)item; (void)data; execute_action(ACT_TRASH); }

static gboolean handle_context_menu(GdkEventButton *ev, gboolean is_row) {
    GtkWidget *menu = gtk_menu_new();
    GtkWidget *item;

    gboolean in_trash = is_in_trash();

    if (is_row) {
        if (!in_trash) {
            item = gtk_menu_item_new_with_label("Open");
            g_signal_connect(item, "activate", G_CALLBACK(on_menu_open), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        }

        GList *sel = get_selected_paths();
        if (sel && sel->data) {
            const char *path = sel->data;

            if (in_trash) {
                item = gtk_menu_item_new_with_label("Restore");
                g_signal_connect(item, "activate", G_CALLBACK(on_menu_restore_from_trash), NULL);
                gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

                item = gtk_menu_item_new_with_label("Delete Permanently");
                g_signal_connect(item, "activate", G_CALLBACK(on_menu_delete_permanently), NULL);
                gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

                gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

                item = gtk_menu_item_new_with_label("Properties...");
                g_signal_connect(item, "activate", G_CALLBACK(on_menu_properties), NULL);
                gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
            } else {
                if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
                    item = gtk_menu_item_new_with_label("Pin to Bookmarks");
                    g_signal_connect(item, "activate", G_CALLBACK(on_menu_pin_folder), NULL);
                    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
                } else {
                    item = gtk_menu_item_new_with_label("Set Default App...");
                    g_signal_connect(item, "activate", G_CALLBACK(on_menu_set_default_app), NULL);
                    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
                }

                GtkWidget *compress_menu = gtk_menu_new();
                GtkWidget *compress_item = gtk_menu_item_new_with_label("Compress to...");
                gtk_menu_item_set_submenu(GTK_MENU_ITEM(compress_item), compress_menu);

                GtkWidget *sub_zip = gtk_menu_item_new_with_label("ZIP (.zip)");
                g_signal_connect(sub_zip, "activate", G_CALLBACK(on_menu_compress_zip), NULL);
                gtk_menu_shell_append(GTK_MENU_SHELL(compress_menu), sub_zip);

                GtkWidget *sub_tar = gtk_menu_item_new_with_label("TAR.GZ (.tar.gz)");
                g_signal_connect(sub_tar, "activate", G_CALLBACK(on_menu_compress_tar), NULL);
                gtk_menu_shell_append(GTK_MENU_SHELL(compress_menu), sub_tar);

                GtkWidget *sub_7z = gtk_menu_item_new_with_label("7Z (.7z)");
                g_signal_connect(sub_7z, "activate", G_CALLBACK(on_menu_compress_7z), NULL);
                gtk_menu_shell_append(GTK_MENU_SHELL(compress_menu), sub_7z);

                gtk_menu_shell_append(GTK_MENU_SHELL(menu), compress_item);

                const char *ext = strrchr(path, '.');
                gboolean is_arch = ext && (
                    g_ascii_strcasecmp(ext, ".zip") == 0 || g_ascii_strcasecmp(ext, ".7z") == 0 ||
                    g_ascii_strcasecmp(ext, ".rar") == 0 || g_ascii_strcasecmp(ext, ".tar") == 0 ||
                    g_ascii_strcasecmp(ext, ".gz") == 0  || g_ascii_strcasecmp(ext, ".xz") == 0
                );
                if (is_arch) {
                    GtkWidget *extract_menu = gtk_menu_new();
                    GtkWidget *extract_item = gtk_menu_item_new_with_label("Extract...");
                    gtk_menu_item_set_submenu(GTK_MENU_ITEM(extract_item), extract_menu);

                    GtkWidget *sub_ext = gtk_menu_item_new_with_label("Extract Here");
                    g_signal_connect(sub_ext, "activate", G_CALLBACK(on_menu_extract_archive), NULL);
                    gtk_menu_shell_append(GTK_MENU_SHELL(extract_menu), sub_ext);

                    gtk_menu_shell_append(GTK_MENU_SHELL(menu), extract_item);
                }
            }
        }

        if (!in_trash) {
            if (app.custom_actions) {
                GtkWidget *custom_submenu = gtk_menu_new();
                GtkWidget *custom_item = gtk_menu_item_new_with_label("Custom Actions");
                gtk_menu_item_set_submenu(GTK_MENU_ITEM(custom_item), custom_submenu);

                for (GList *l = app.custom_actions; l != NULL; l = l->next) {
                    CustomAction *ca = l->data;
                    GtkWidget *sub_i = gtk_menu_item_new_with_label(ca->name);
                    g_signal_connect(sub_i, "activate", G_CALLBACK(execute_custom_action), ca->command);
                    gtk_menu_shell_append(GTK_MENU_SHELL(custom_submenu), sub_i);
                }
                gtk_menu_shell_append(GTK_MENU_SHELL(menu), custom_item);
            }

            free_string_list(&sel);

            item = gtk_menu_item_new_with_label("Rename");
            g_signal_connect(item, "activate", G_CALLBACK(on_menu_rename), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

            gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

            item = gtk_menu_item_new_with_label("Copy");
            g_signal_connect(item, "activate", G_CALLBACK(on_menu_copy), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

            item = gtk_menu_item_new_with_label("Cut");
            g_signal_connect(item, "activate", G_CALLBACK(on_menu_cut), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

            gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
            item = gtk_menu_item_new_with_label("Properties...");
            g_signal_connect(item, "activate", G_CALLBACK(on_menu_properties), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
            item = gtk_menu_item_new_with_label("Move to Trash");
            g_signal_connect(item, "activate", G_CALLBACK(on_menu_trash), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        } else {
            free_string_list(&sel);
        }
    } else {
        if (in_trash) {
            item = gtk_menu_item_new_with_label("Empty Trash");
            g_signal_connect(item, "activate", G_CALLBACK(on_menu_empty_trash), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

            gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
        } else {
            item = gtk_menu_item_new_with_label("New File");
            g_signal_connect(item, "activate", G_CALLBACK(on_menu_new_file), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

            item = gtk_menu_item_new_with_label("New Directory");
            g_signal_connect(item, "activate", G_CALLBACK(on_menu_new_dir), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

            item = gtk_menu_item_new_with_label("Paste");
            g_signal_connect(item, "activate", G_CALLBACK(on_menu_paste), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

            gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
        }

        GtkWidget *sort_submenu = gtk_menu_new();
        GtkWidget *sort_item = gtk_menu_item_new_with_label("Sort By");
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(sort_item), sort_submenu);

        item = gtk_menu_item_new_with_label("Name");
        g_signal_connect(item, "activate", G_CALLBACK(on_menu_sort_name), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(sort_submenu), item);

        item = gtk_menu_item_new_with_label("Size");
        g_signal_connect(item, "activate", G_CALLBACK(on_menu_sort_size), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(sort_submenu), item);

        item = gtk_menu_item_new_with_label("Date Modified");
        g_signal_connect(item, "activate", G_CALLBACK(on_menu_sort_time), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(sort_submenu), item);

        gtk_menu_shell_append(GTK_MENU_SHELL(menu), sort_item);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

        item = gtk_menu_item_new_with_label("View as List");
        g_signal_connect(item, "activate", G_CALLBACK(on_menu_view_list), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

        item = gtk_menu_item_new_with_label("View as Icons");
        g_signal_connect(item, "activate", G_CALLBACK(on_menu_view_icons), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

        if (!in_trash) {
            item = gtk_menu_item_new_with_label("Open Terminal Here");
            g_signal_connect(item, "activate", G_CALLBACK(on_menu_term), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        }

        item = gtk_menu_item_new_with_label("Disk Usage (dua)...");
        g_signal_connect_swapped(item, "activate", G_CALLBACK(execute_action), GINT_TO_POINTER(ACT_DISK_USAGE));
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

        item = gtk_menu_item_new_with_label("Refresh");
        g_signal_connect(item, "activate", G_CALLBACK(on_menu_refresh), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

        if (!in_trash) {
            item = gtk_menu_item_new_with_label("Preferences");
            g_signal_connect(item, "activate", G_CALLBACK(on_menu_settings), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

            item = gtk_menu_item_new_with_label("Custom Actions Editor");
            g_signal_connect(item, "activate", G_CALLBACK(open_custom_actions_dialog), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        }
    }

    gtk_widget_show_all(menu);
    gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)ev);
    return TRUE;
}

static gboolean debounce_zoom_populate_cb(gpointer data) {
    (void)data;
    app.zoom_debounce_id = 0;
    if (!app.is_quitting) {
        populate_view_from_entries();
    }
    return G_SOURCE_REMOVE;
}

static gboolean on_view_scroll_event(GtkWidget *widget, GdkEventScroll *ev, gpointer data) {
    (void)widget; (void)data;
    if ((ev->state & GDK_CONTROL_MASK) != 0) {
        if (ev->direction == GDK_SCROLL_UP || (ev->direction == GDK_SCROLL_SMOOTH && ev->delta_y < 0)) {
            app.icon_size += 16;
            if (app.icon_size > 256) app.icon_size = 256;
        } else if (ev->direction == GDK_SCROLL_DOWN || (ev->direction == GDK_SCROLL_SMOOTH && ev->delta_y > 0)) {
            app.icon_size -= 16;
            if (app.icon_size < 32) app.icon_size = 32;
        }
        if (app.icon_view && GTK_IS_ICON_VIEW(app.icon_view)) {
            gtk_icon_view_set_item_width(GTK_ICON_VIEW(app.icon_view), app.icon_size + 24);
        }
        save_config();
        if (app.zoom_debounce_id > 0) {
            g_source_remove(app.zoom_debounce_id);
        }
        app.zoom_debounce_id = g_timeout_add(80, debounce_zoom_populate_cb, NULL);
        return TRUE;
    }
    return FALSE;
}


/* ==========================================================================
 * Shared bump arena & fast path helpers (used by sf-style search and da-style dua)
 * ========================================================================== */

#define FM_ARENA_BLOCK_SIZE (64u * 1024u)

typedef struct FmArenaBlock {
    struct FmArenaBlock *next;
    size_t cap;
    size_t used;
    unsigned char data[];
} FmArenaBlock;

typedef struct {
    FmArenaBlock *head;
    FmArenaBlock *cur;
} FmArena;

static FmArenaBlock *fm_arena_new_block(size_t cap) {
    FmArenaBlock *b = g_malloc(sizeof(FmArenaBlock) + cap);
    b->next = NULL;
    b->cap = cap;
    b->used = 0;
    return b;
}

static void *fm_arena_alloc(FmArena *a, size_t size, size_t align) {
    if (!a->head) {
        size_t need = size + align;
        size_t cap = need > FM_ARENA_BLOCK_SIZE ? need : FM_ARENA_BLOCK_SIZE;
        a->head = fm_arena_new_block(cap);
        a->cur = a->head;
    }
    FmArenaBlock *b = a->cur;
    size_t mask = align - 1;
    size_t pos = (b->used + mask) & ~mask;
    if (pos + size > b->cap) {
        if (b->next && size <= b->next->cap) {
            b = b->next;
            b->used = 0;
            a->cur = b;
            pos = 0;
        } else {
            size_t need = size + align;
            size_t cap = need > FM_ARENA_BLOCK_SIZE ? need : FM_ARENA_BLOCK_SIZE;
            FmArenaBlock *nb = fm_arena_new_block(cap);
            nb->next = b->next;
            b->next = nb;
            a->cur = nb;
            b = nb;
            pos = 0;
        }
    }
    b->used = pos + size;
    return b->data + pos;
}

static char *fm_arena_strdup_n(FmArena *a, const char *s, size_t len) {
    char *p = fm_arena_alloc(a, len + 1, 1);
    if (len > 0) memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

static char *fm_arena_strdup(FmArena *a, const char *s) {
    return fm_arena_strdup_n(a, s, strlen(s));
}

static void fm_arena_reset(FmArena *a) {
    if (!a->head) return;
    for (FmArenaBlock *b = a->head; b; b = b->next) {
        if (b->used == 0) break;
        b->used = 0;
    }
    a->cur = a->head;
}

static void fm_arena_free(FmArena *a) {
    FmArenaBlock *b = a->head;
    while (b) {
        FmArenaBlock *next = b->next;
        g_free(b);
        b = next;
    }
    a->head = NULL;
    a->cur = NULL;
}

static inline bool fm_is_dot_entry(const char *name) {
    return name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'));
}

static size_t fm_join_path_n(char *out, size_t out_sz, const char *dir, size_t dlen,
                             const char *name, size_t nlen) {
    if (out_sz == 0) return 0;
    if (dlen == 1 && dir[0] == '/') {
        size_t copy = nlen < out_sz - 2 ? nlen : out_sz - 2;
        out[0] = '/';
        memcpy(out + 1, name, copy);
        out[1 + copy] = '\0';
        return 1 + copy;
    }
    size_t pos = dlen < out_sz - 1 ? dlen : out_sz - 1;
    memcpy(out, dir, pos);
    if (pos < out_sz - 1) out[pos++] = '/';
    size_t rem = out_sz - 1 - pos;
    size_t copy = nlen < rem ? nlen : rem;
    memcpy(out + pos, name, copy);
    out[pos + copy] = '\0';
    return pos + copy;
}

static void fm_join_path(char *out, size_t out_sz, const char *dir, const char *name) {
    fm_join_path_n(out, out_sz, dir, strlen(dir), name, strlen(name));
}

/* ==========================================================================
 * Broot Search Dialog — sf-style engine & tree view
 * ========================================================================== */

#define SF_MAX_SEARCH       256
#define SF_MAX_TOKENS       32
#define SF_MAX_DEPTH_SEARCH 8
#define SF_MAX_SCAN_NODES   80000
#define SF_MAX_SEARCH_HITS  1500
#define SF_MAX_DEPTH_BITS   64
#define SF_PEEK_ITEMS       3
#define SF_MAX_WORKERS      8
#define SF_LOCAL_Q_FLUSH    16

static const unsigned char sf_ascii_lower[256] = {
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,
    0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,
    0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,0x29,0x2a,0x2b,0x2c,0x2d,0x2e,0x2f,
    0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f,
    0x40,0x61,0x62,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x6b,0x6c,0x6d,0x6e,0x6f,
    0x70,0x71,0x72,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x5b,0x5c,0x5d,0x5e,0x5f,
    0x60,0x61,0x62,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x6b,0x6c,0x6d,0x6e,0x6f,
    0x70,0x71,0x72,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x7b,0x7c,0x7d,0x7e,0x7f,
    0x80,0x81,0x82,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8a,0x8b,0x8c,0x8d,0x8e,0x8f,
    0x90,0x91,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0x9b,0x9c,0x9d,0x9e,0x9f,
    0xa0,0xa1,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xab,0xac,0xad,0xae,0xaf,
    0xb0,0xb1,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xbb,0xbc,0xbd,0xbe,0xbf,
    0xc0,0xc1,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xcb,0xcc,0xcd,0xce,0xcf,
    0xd0,0xd1,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xdb,0xdc,0xdd,0xde,0xdf,
    0xe0,0xe1,0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xeb,0xec,0xed,0xee,0xef,
    0xf0,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa,0xfb,0xfc,0xfd,0xfe,0xff
};

enum {
    SF_RF_DIR        = 1u << 0,
    SF_RF_DIR_TARGET = 1u << 1,
    SF_RF_SYMLINK    = 1u << 2,
    SF_RF_HAS_MORE   = 1u << 3,
    SF_RF_UNLISTED   = 1u << 4,
    SF_RF_ROOT       = 1u << 5,
    SF_RF_LAST       = 1u << 6
};

typedef struct {
    const char *name;
    const char *path;
    const char *link_target;
    uint64_t    branch_mask;
    int         score;
    int16_t     depth;
    uint8_t     flags;
} SfRow;

typedef struct {
    SfRow *items;
    size_t len;
    size_t cap;
} SfRowList;

typedef struct {
    char *name;
    char *path;
    char *link_target;
    bool  is_dir;
    bool  is_dir_target;
    bool  is_symlink;
} SfDirEntry;

typedef struct {
    uint16_t off;
    uint16_t len;
    uint16_t cp_off;
    uint16_t cp_len;
} SfQueryToken;

typedef struct {
    char         raw[SF_MAX_SEARCH];
    char         folded[SF_MAX_SEARCH];
    uint32_t     cps[SF_MAX_SEARCH];
    uint32_t     tok_cps[SF_MAX_SEARCH];
    SfQueryToken tokens[SF_MAX_TOKENS];
    uint16_t     raw_len;
    uint16_t     cp_len;
    uint16_t     ntokens;
    bool         case_sens;
    bool         is_ascii;
} SfCompiledQuery;

typedef struct {
    const char *rel;
    const char *path;
    const char *link_target;
    int         score;
    uint16_t    name_off;
    uint16_t    rel_len;
    uint16_t    path_len;
    uint8_t     flags;
} SfSearchHit;

typedef struct {
    const char *dir_path;
    const char *rel_prefix;
    uint16_t    dir_len;
    uint16_t    rel_len;
    int16_t     depth;
} SfQueueItem;

typedef struct SfSNode {
    const char     *name;
    const char     *path;
    const char     *link_target;
    struct SfSNode *first_child;
    struct SfSNode *next_sibling;
    struct SfSNode **sorted_children;
    uint32_t        name_len;
    uint32_t        child_len;
    int             self_score;
    int             best_score;
    uint8_t         flags;
} SfSNode;

typedef struct {
    const SfSNode *parent;
    SfSNode       *node;
    uint32_t       hash;
} SfHashSlot;

typedef struct {
    SfHashSlot *slots;
    size_t      cap;
    size_t      len;
} SfSNodeMap;

struct SfSearchPool;

typedef struct {
    struct SfSearchPool *pool;
    FmArena              arena;
    SfSearchHit         *hits;
    size_t               hits_len;
    size_t               hits_cap;
    SfQueueItem         *local_q;
    size_t               local_q_len;
    size_t               local_q_cap;
} SfWorkerArg;

typedef struct SfSearchPool {
    pthread_t       *threads;
    SfWorkerArg     *args;
    int              nworkers;
    bool             initialized;
    SfQueueItem     *q;
    size_t           q_head;
    size_t           q_tail;
    size_t           q_cap;
    int              active_workers;
    int              workers_done;
    int              scanned;
    int              hits_total;
    bool             stop;
    bool             shutdown;
    bool             include_hidden;
    uint64_t         generation;
    SfCompiledQuery  cq;
    FmArena          tree_arena;
    SfSNodeMap       node_map;
    pthread_mutex_t  mu;
    pthread_cond_t   cv_work;
    pthread_cond_t   cv_done;
} SfSearchPool;

enum {
    BR_COL_ICON,
    BR_COL_MARKUP,
    BR_COL_FULL_PATH,
    BR_COL_FLAGS,
    BR_NUM_COLS
};

typedef struct {
    GtkWidget    *dialog;
    GtkWidget    *entry;
    GtkWidget    *hidden_chk;
    GtkWidget    *tree_view;
    GtkListStore *store;
    GtkWidget    *status_lbl;
    GtkWidget    *root_lbl;

    char          root[PATH_MAX];
    char        **hist;
    size_t        hist_len;
    size_t        hist_cap;
    bool          include_hidden;
    FmArena       row_arena;
    SfRowList     rows;
    SfSearchPool  pool;
    guint         debounce_id;
    gboolean      closed;
} BrootSearchCtx;

static inline uint32_t sf_utf8_decode(const char *s, size_t *step) {
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) {
        *step = 1;
        return c;
    }
    if ((c & 0xE0) == 0xC0 && s[1]) {
        *step = 2;
        return ((uint32_t)(c & 0x1F) << 6) | (uint32_t)((unsigned char)s[1] & 0x3F);
    }
    if ((c & 0xF0) == 0xE0 && s[1] && s[2]) {
        *step = 3;
        return ((uint32_t)(c & 0x0F) << 12) |
               ((uint32_t)((unsigned char)s[1] & 0x3F) << 6) |
               (uint32_t)((unsigned char)s[2] & 0x3F);
    }
    if ((c & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
        *step = 4;
        return ((uint32_t)(c & 0x07) << 18) |
               ((uint32_t)((unsigned char)s[1] & 0x3F) << 12) |
               ((uint32_t)((unsigned char)s[2] & 0x3F) << 6) |
               (uint32_t)((unsigned char)s[3] & 0x3F);
    }
    *step = 1;
    return c;
}

static inline bool sf_cp_is_upper(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return true;
    if (cp >= 0x0410u && cp <= 0x042Fu) return true;
    if (cp == 0x0401u) return true;
    return false;
}

static inline uint32_t sf_cp_to_lower(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32u;
    if (cp >= 0x0410u && cp <= 0x042Fu) return cp + 0x20u;
    if (cp == 0x0401u) return 0x0451u;
    return cp;
}

static bool sf_query_is_case_sensitive(const char *q) {
    const char *p = q;
    while (*p) {
        size_t step = 1;
        uint32_t cp = sf_utf8_decode(p, &step);
        if (sf_cp_is_upper(cp)) return true;
        p += step;
    }
    return false;
}

static inline bool sf_cp_eq(uint32_t a, uint32_t b, bool case_sens) {
    return case_sens ? (a == b) : (sf_cp_to_lower(a) == sf_cp_to_lower(b));
}

static int sf_cmp_utf8_ci(const char *a, const char *b) {
    while (*a && *b) {
        unsigned char ua = (unsigned char)*a;
        unsigned char ub = (unsigned char)*b;
        if (ua < 0x80 && ub < 0x80) {
            unsigned char la = sf_ascii_lower[ua];
            unsigned char lb = sf_ascii_lower[ub];
            if (la != lb) return (la < lb) ? -1 : 1;
            a++;
            b++;
            continue;
        }
        size_t sa = 1, sb = 1;
        uint32_t ca = sf_cp_to_lower(sf_utf8_decode(a, &sa));
        uint32_t cb = sf_cp_to_lower(sf_utf8_decode(b, &sb));
        if (ca != cb) return (ca < cb) ? -1 : 1;
        a += sa;
        b += sb;
    }
    if (*a) return 1;
    if (*b) return -1;
    return 0;
}

static size_t sf_utf8_strlen_n(const char *s, size_t byte_len) {
    size_t n = 0;
    for (size_t i = 0; i < byte_len; i++) {
        if (((unsigned char)s[i] & 0xC0) != 0x80) n++;
    }
    return n;
}

static inline bool sf_is_sep_char(char c) {
    return c == '/' || c == '\\' || c == ' ' || c == '.' || c == '_' || c == '-';
}

static inline bool sf_is_tok_sep(char c) {
    return c == '/' || c == '\\' || c == ' ' || c == '.';
}

static void sf_compile_query(SfCompiledQuery *cq, const char *q) {
    size_t qlen = strlen(q);
    if (qlen >= SF_MAX_SEARCH) qlen = SF_MAX_SEARCH - 1;
    memcpy(cq->raw, q, qlen);
    cq->raw[qlen] = '\0';
    cq->raw_len = (uint16_t)qlen;
    cq->case_sens = false;
    cq->is_ascii = true;
    cq->cp_len = 0;
    cq->ntokens = 0;

    for (size_t i = 0; i < qlen; i++) {
        unsigned char c = (unsigned char)cq->raw[i];
        if (c >= 0x80) cq->is_ascii = false;
        if (c >= 'A' && c <= 'Z') cq->case_sens = true;
    }

    if (!cq->is_ascii) {
        size_t pos = 0;
        while (pos < qlen) {
            size_t step = 1;
            uint32_t cp = sf_utf8_decode(cq->raw + pos, &step);
            if (sf_cp_is_upper(cp)) cq->case_sens = true;
            pos += step;
        }
    }

    size_t pos = 0;
    while (pos < qlen && cq->cp_len < SF_MAX_SEARCH - 1) {
        size_t step = 1;
        uint32_t cp = sf_utf8_decode(cq->raw + pos, &step);
        cq->cps[cq->cp_len++] = cq->case_sens ? cp : sf_cp_to_lower(cp);
        pos += step;
    }

    if (cq->is_ascii) {
        for (size_t i = 0; i < qlen; i++) {
            unsigned char c = (unsigned char)cq->raw[i];
            cq->folded[i] = cq->case_sens ? (char)c : (char)sf_ascii_lower[c];
        }
        cq->folded[qlen] = '\0';
    } else {
        memcpy(cq->folded, cq->raw, qlen + 1);
    }

    size_t tpos = 0;
    uint16_t tok_cp_pos = 0;
    while (tpos < qlen && cq->ntokens < SF_MAX_TOKENS) {
        while (tpos < qlen && sf_is_tok_sep(cq->raw[tpos])) tpos++;
        if (tpos >= qlen) break;
        size_t start = tpos;
        uint16_t cp_start = tok_cp_pos;
        while (tpos < qlen && !sf_is_tok_sep(cq->raw[tpos])) {
            size_t step = 1;
            uint32_t cp = sf_utf8_decode(cq->raw + tpos, &step);
            if (tok_cp_pos < SF_MAX_SEARCH - 1) {
                cq->tok_cps[tok_cp_pos++] = cq->case_sens ? cp : sf_cp_to_lower(cp);
            }
            tpos += step;
        }
        SfQueryToken *tk = &cq->tokens[cq->ntokens++];
        tk->off = (uint16_t)start;
        tk->len = (uint16_t)(tpos - start);
        tk->cp_off = cp_start;
        tk->cp_len = (uint16_t)(tok_cp_pos - cp_start);
    }
}

static const char *sf_find_substr_ascii(const char *hay, size_t hlen,
                                        const char *ndl, size_t nlen,
                                        bool case_sens) {
    if (nlen == 0) return hay;
    if (nlen > hlen) return NULL;
    size_t limit = hlen - nlen;
    unsigned char first = (unsigned char)ndl[0];
    if (case_sens) {
        const char *p = hay;
        const char *end = hay + limit + 1;
        while (p < end) {
            const char *m = memchr(p, (int)first, (size_t)(end - p));
            if (!m) return NULL;
            if (nlen == 1 || memcmp(m + 1, ndl + 1, nlen - 1) == 0) return m;
            p = m + 1;
        }
        return NULL;
    }
    for (size_t i = 0; i <= limit; i++) {
        if (sf_ascii_lower[(unsigned char)hay[i]] != first) continue;
        size_t j = 1;
        while (j < nlen && sf_ascii_lower[(unsigned char)hay[i + j]] == (unsigned char)ndl[j]) {
            j++;
        }
        if (j == nlen) return hay + i;
    }
    return NULL;
}

static const char *sf_find_substr_cps(const char *hay, const uint32_t *ndl_cps,
                                      size_t ncp, bool case_sens, size_t *match_bytes) {
    if (ncp == 0) {
        if (match_bytes) *match_bytes = 0;
        return hay;
    }
    uint32_t first = ndl_cps[0];
    for (const char *h = hay; *h; ) {
        size_t sh = 1;
        uint32_t ch = sf_utf8_decode(h, &sh);
        uint32_t cf = case_sens ? ch : sf_cp_to_lower(ch);
        if (cf == first) {
            const char *hp = h + sh;
            size_t k = 1;
            while (k < ncp && *hp) {
                size_t s2 = 1;
                uint32_t c2 = sf_utf8_decode(hp, &s2);
                if ((case_sens ? c2 : sf_cp_to_lower(c2)) != ndl_cps[k]) break;
                hp += s2;
                k++;
            }
            if (k == ncp) {
                if (match_bytes) *match_bytes = (size_t)(hp - h);
                return h;
            }
        }
        h += sh;
    }
    return NULL;
}

static const char *sf_find_substr_smart(const char *haystack, const char *needle,
                                        bool case_sens, size_t *match_bytes) {
    if (!needle || !*needle) {
        if (match_bytes) *match_bytes = 0;
        return haystack;
    }
    for (const char *h = haystack; *h; ) {
        const char *hp = h;
        const char *np = needle;
        while (*hp && *np) {
            size_t sh = 1, sn = 1;
            uint32_t ch = sf_utf8_decode(hp, &sh);
            uint32_t cn = sf_utf8_decode(np, &sn);
            if (!sf_cp_eq(ch, cn, case_sens)) break;
            hp += sh;
            np += sn;
        }
        if (*np == '\0') {
            if (match_bytes) *match_bytes = (size_t)(hp - h);
            return h;
        }
        size_t step = 1;
        (void)sf_utf8_decode(h, &step);
        h += step;
    }
    return NULL;
}

static int sf_fuzzy_score_str_ascii(const char *text, size_t tlen,
                                    const char *folded_q, size_t qlen,
                                    int base_bonus, bool case_sens) {
    if (qlen == 0) return 1;
    if (qlen > tlen) return 0;

    const char *sub = sf_find_substr_ascii(text, tlen, folded_q, qlen, case_sens);
    if (sub) {
        int score = 300 + base_bonus;
        if (sub == text) score += 100;
        else if (sf_is_sep_char(sub[-1])) score += 50;
        score -= (int)sf_utf8_strlen_n(text, tlen);
        return score > 1 ? score : 1;
    }

    int score = base_bonus;
    int consec = 0;
    size_t qi = 0;
    size_t prev_end = (size_t)-1;

    for (size_t i = 0; i < tlen && qi < qlen; i++) {
        unsigned char c = (unsigned char)text[i];
        unsigned char fc = case_sens ? c : sf_ascii_lower[c];
        if (fc == (unsigned char)folded_q[qi]) {
            score += 12;
            if (prev_end == i) {
                consec++;
                score += 18 * consec;
            } else {
                consec = 0;
            }
            if (i == 0 || sf_is_sep_char(text[i - 1])) {
                score += 16;
            }
            prev_end = i + 1;
            qi++;
        }
    }

    if (qi != qlen) return 0;
    score -= (int)(sf_utf8_strlen_n(text, tlen) / 3);
    return score > 1 ? score : 1;
}

static int sf_fuzzy_score_str_utf8(const char *text, size_t tlen,
                                   const uint32_t *q_cps, size_t q_len,
                                   int base_bonus, bool case_sens) {
    if (q_len == 0) return 1;

    size_t match_bytes = 0;
    const char *sub = sf_find_substr_cps(text, q_cps, q_len, case_sens, &match_bytes);
    if (sub) {
        int score = 300 + base_bonus;
        if (sub == text) score += 100;
        else if (sf_is_sep_char(sub[-1])) score += 50;
        score -= (int)sf_utf8_strlen_n(text, tlen);
        return score > 1 ? score : 1;
    }

    int score = base_bonus;
    int consec = 0;
    const char *p = text;
    const char *end = text + tlen;
    size_t qi = 0;
    const char *prev_end = NULL;

    while (p < end && qi < q_len) {
        size_t sp = 1;
        uint32_t cp = sf_utf8_decode(p, &sp);
        uint32_t cf = case_sens ? cp : sf_cp_to_lower(cp);
        if (cf == q_cps[qi]) {
            score += 12;
            if (prev_end && p == prev_end) {
                consec++;
                score += 18 * consec;
            } else {
                consec = 0;
            }
            if (p == text || sf_is_sep_char(p[-1])) {
                score += 16;
            }
            prev_end = p + sp;
            qi++;
        }
        p += sp;
    }

    if (qi != q_len) return 0;
    score -= (int)(sf_utf8_strlen_n(text, tlen) / 3);
    return score > 1 ? score : 1;
}

static int sf_fuzzy_score_entry_compiled(const char *rel_path, size_t rel_len,
                                         const char *name, size_t name_len,
                                         const SfCompiledQuery *cq) {
    if (cq->raw_len == 0) return 1;

    bool has_prefix = (rel_path != name);
    int sc;

    if (cq->is_ascii) {
        sc = sf_fuzzy_score_str_ascii(name, name_len, cq->folded, cq->raw_len, 120, cq->case_sens);
        if (sc > 0) return sc;
        if (!has_prefix) return 0;

        sc = sf_fuzzy_score_str_ascii(rel_path, rel_len, cq->folded, cq->raw_len, 0, cq->case_sens);
        if (sc > 0) return sc;

        if (cq->ntokens == 0) return 0;

        int total = 0;
        const char *cursor = rel_path;
        const char *rend = rel_path + rel_len;
        for (uint16_t t = 0; t < cq->ntokens; t++) {
            const SfQueryToken *tk = &cq->tokens[t];
            const char *tok = cq->folded + tk->off;
            size_t tlen = tk->len;
            size_t rem = (size_t)(rend - cursor);
            const char *hit = sf_find_substr_ascii(cursor, rem, tok, tlen, cq->case_sens);
            if (hit) {
                int bonus = (hit == cursor || sf_is_sep_char(hit[-1])) ? 40 : 15;
                total += 80 + bonus;
                cursor = hit + tlen;
            } else {
                const char *p = cursor;
                size_t qi = 0;
                const char *prev_end = NULL;
                int sub_sc = 0;
                while (p < rend && qi < tlen) {
                    unsigned char c = (unsigned char)*p;
                    unsigned char fc = cq->case_sens ? c : sf_ascii_lower[c];
                    if (fc == (unsigned char)tok[qi]) {
                        sub_sc += 10;
                        if (prev_end && p == prev_end) sub_sc += 12;
                        if (p == rel_path || sf_is_sep_char(p[-1])) sub_sc += 10;
                        prev_end = p + 1;
                        qi++;
                    }
                    p++;
                }
                if (qi != tlen) return 0;
                total += sub_sc;
                cursor = p;
            }
        }
        total -= (int)(sf_utf8_strlen_n(rel_path, rel_len) / 4);
        return total > 1 ? total : 1;
    }

    sc = sf_fuzzy_score_str_utf8(name, name_len, cq->cps, cq->cp_len, 120, cq->case_sens);
    if (sc > 0) return sc;
    if (!has_prefix) return 0;

    sc = sf_fuzzy_score_str_utf8(rel_path, rel_len, cq->cps, cq->cp_len, 0, cq->case_sens);
    if (sc > 0) return sc;

    if (cq->ntokens == 0) return 0;

    int total = 0;
    const char *cursor = rel_path;
    const char *rend = rel_path + rel_len;
    for (uint16_t t = 0; t < cq->ntokens; t++) {
        const SfQueryToken *tk = &cq->tokens[t];
        const uint32_t *tcps = cq->tok_cps + tk->cp_off;
        size_t tcp_len = tk->cp_len;
        size_t match_bytes = 0;
        const char *hit = sf_find_substr_cps(cursor, tcps, tcp_len, cq->case_sens, &match_bytes);
        if (hit) {
            int bonus = (hit == cursor || sf_is_sep_char(hit[-1])) ? 40 : 15;
            total += 80 + bonus;
            cursor = hit + match_bytes;
        } else {
            const char *p = cursor;
            size_t qi = 0;
            const char *prev_end = NULL;
            int sub_sc = 0;
            while (p < rend && qi < tcp_len) {
                size_t sp = 1;
                uint32_t cp = sf_utf8_decode(p, &sp);
                if ((cq->case_sens ? cp : sf_cp_to_lower(cp)) == tcps[qi]) {
                    sub_sc += 10;
                    if (prev_end && p == prev_end) sub_sc += 12;
                    if (p == rel_path || sf_is_sep_char(p[-1])) sub_sc += 10;
                    prev_end = p + sp;
                    qi++;
                }
                p += sp;
            }
            if (qi != tcp_len) return 0;
            total += sub_sc;
            cursor = p;
        }
    }
    total -= (int)(sf_utf8_strlen_n(rel_path, rel_len) / 4);
    return total > 1 ? total : 1;
}

static SfRow *sf_row_list_push(SfRowList *rl) {
    if (rl->len == rl->cap) {
        rl->cap = rl->cap ? rl->cap * 2 : 256;
        rl->items = g_realloc(rl->items, rl->cap * sizeof(SfRow));
    }
    SfRow *r = &rl->items[rl->len++];
    memset(r, 0, sizeof(*r));
    return r;
}

static int sf_cmp_dir_entry(const void *a, const void *b) {
    const SfDirEntry *ea = (const SfDirEntry *)a;
    const SfDirEntry *eb = (const SfDirEntry *)b;
    return sf_cmp_utf8_ci(ea->name, eb->name);
}

static SfDirEntry *sf_read_dir_sorted(const char *dir_path, bool include_hidden,
                                      size_t *out_count, FmArena *a) {
    *out_count = 0;
    DIR *dp = opendir(dir_path);
    if (!dp) return NULL;

    size_t dlen = strlen(dir_path);
    size_t cap = 32;
    size_t len = 0;
    SfDirEntry *list = g_malloc(cap * sizeof(SfDirEntry));

    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        const char *dname = de->d_name;
        if (fm_is_dot_entry(dname)) continue;
        if (!include_hidden && dname[0] == '.') continue;
        if (len == cap) {
            cap *= 2;
            list = g_realloc(list, cap * sizeof(SfDirEntry));
        }

        size_t nlen = strlen(dname);
        char full[PATH_MAX];
        size_t flen = fm_join_path_n(full, sizeof(full), dir_path, dlen, dname, nlen);

        bool is_dir = false;
        bool is_symlink = false;
        bool is_dir_target = false;
        bool type_known = false;

#if defined(DT_DIR) && defined(DT_REG) && defined(DT_LNK)
        if (de->d_type == DT_DIR) {
            is_dir = true;
            is_dir_target = true;
            type_known = true;
        } else if (de->d_type == DT_REG) {
            type_known = true;
        } else if (de->d_type == DT_LNK) {
            is_symlink = true;
            type_known = true;
        }
#endif
        if (!type_known) {
            struct stat lst;
            if (lstat(full, &lst) != 0) continue;
            is_dir = S_ISDIR(lst.st_mode);
            is_symlink = S_ISLNK(lst.st_mode);
            is_dir_target = is_dir;
        }

        SfDirEntry *e = &list[len++];
        e->name = fm_arena_strdup_n(a, dname, nlen);
        e->path = fm_arena_strdup_n(a, full, flen);
        e->is_symlink = is_symlink;
        e->is_dir = is_dir;
        e->is_dir_target = is_dir_target;
        e->link_target = NULL;

        if (is_symlink) {
            char target[PATH_MAX];
            ssize_t r = readlink(full, target, sizeof(target) - 1);
            if (r > 0) {
                target[r] = '\0';
                e->link_target = fm_arena_strdup_n(a, target, (size_t)r);
            }
            struct stat tst;
            if (stat(full, &tst) == 0 && S_ISDIR(tst.st_mode)) {
                e->is_dir_target = true;
            }
        }
    }
    closedir(dp);

    if (len > 1) {
        qsort(list, len, sizeof(SfDirEntry), sf_cmp_dir_entry);
    }
    *out_count = len;
    return list;
}

static bool sf_dir_has_children(const char *dir_path, bool include_hidden) {
    DIR *dp = opendir(dir_path);
    if (!dp) return false;
    struct dirent *de;
    bool found = false;
    while ((de = readdir(dp)) != NULL) {
        if (fm_is_dot_entry(de->d_name)) continue;
        if (!include_hidden && de->d_name[0] == '.') continue;
        found = true;
        break;
    }
    closedir(dp);
    return found;
}

static void sf_build_browse_dir(BrootSearchCtx *ctx, const char *dir_path, int depth,
                                uint64_t mask, int max_items) {
    FmArena tmp = {0};
    size_t count = 0;
    SfDirEntry *entries = sf_read_dir_sorted(dir_path, ctx->include_hidden, &count, &tmp);
    if (!entries || count == 0) {
        g_free(entries);
        fm_arena_free(&tmp);
        return;
    }

    bool show_unlisted = (max_items > 0 && (int)count > max_items);
    size_t limit = show_unlisted ? (size_t)max_items : count;

    for (size_t i = 0; i < limit; i++) {
        SfDirEntry *e = &entries[i];
        bool is_last = (!show_unlisted && i == limit - 1);

        SfRow *r = sf_row_list_push(&ctx->rows);
        r->name = fm_arena_strdup(&ctx->row_arena, e->name);
        r->path = fm_arena_strdup(&ctx->row_arena, e->path);
        r->link_target = e->link_target ? fm_arena_strdup(&ctx->row_arena, e->link_target) : NULL;
        r->depth = (int16_t)depth;
        r->branch_mask = mask;
        if (e->is_dir) r->flags |= SF_RF_DIR;
        if (e->is_dir_target) r->flags |= SF_RF_DIR_TARGET;
        if (e->is_symlink) r->flags |= SF_RF_SYMLINK;
        if (is_last) r->flags |= SF_RF_LAST;

        if (e->is_dir && !e->is_symlink) {
            if (depth == 0) {
                uint64_t next_mask = mask;
                if (!is_last && depth < SF_MAX_DEPTH_BITS)
                    next_mask |= (UINT64_C(1) << depth);
                sf_build_browse_dir(ctx, e->path, depth + 1, next_mask, SF_PEEK_ITEMS);
            } else if (sf_dir_has_children(e->path, ctx->include_hidden)) {
                r->flags |= SF_RF_HAS_MORE;
            }
        }
    }

    if (show_unlisted) {
        SfRow *r = sf_row_list_push(&ctx->rows);
        char buf[64];
        int bn = snprintf(buf, sizeof(buf), "%zu unlisted", count - limit);
        r->name = fm_arena_strdup_n(&ctx->row_arena, buf, bn > 0 ? (size_t)bn : 0);
        r->path = fm_arena_strdup(&ctx->row_arena, dir_path);
        r->depth = (int16_t)depth;
        r->branch_mask = mask;
        r->flags = SF_RF_UNLISTED | SF_RF_LAST;
    }

    g_free(entries);
    fm_arena_free(&tmp);
}

static void sf_worker_push_hit(SfWorkerArg *wa, const char *rel, size_t rel_len,
                               size_t name_off, const char *path, size_t path_len,
                               const char *link_target, size_t link_len,
                               uint8_t flags, int score) {
    if (wa->hits_len == wa->hits_cap) {
        wa->hits_cap = wa->hits_cap ? wa->hits_cap * 2 : 64;
        wa->hits = g_realloc(wa->hits, wa->hits_cap * sizeof(SfSearchHit));
    }
    SfSearchHit *h = &wa->hits[wa->hits_len++];
    h->rel = fm_arena_strdup_n(&wa->arena, rel, rel_len);
    h->path = fm_arena_strdup_n(&wa->arena, path, path_len);
    h->link_target = link_target ? fm_arena_strdup_n(&wa->arena, link_target, link_len) : NULL;
    h->name_off = (uint16_t)name_off;
    h->rel_len = (uint16_t)rel_len;
    h->path_len = (uint16_t)path_len;
    h->flags = flags;
    h->score = score;
}

static void sf_worker_push_local_dir(SfWorkerArg *wa, const char *full, size_t flen,
                                     const char *rel, size_t rlen, int depth) {
    if (wa->local_q_len == wa->local_q_cap) {
        wa->local_q_cap = wa->local_q_cap ? wa->local_q_cap * 2 : 32;
        wa->local_q = g_realloc(wa->local_q, wa->local_q_cap * sizeof(SfQueueItem));
    }
    SfQueueItem *qi = &wa->local_q[wa->local_q_len++];
    qi->dir_path = fm_arena_strdup_n(&wa->arena, full, flen);
    qi->rel_prefix = fm_arena_strdup_n(&wa->arena, rel, rlen);
    qi->dir_len = (uint16_t)flen;
    qi->rel_len = (uint16_t)rlen;
    qi->depth = (int16_t)depth;
}

static void sf_pool_flush_local_q(SfSearchPool *pool, SfWorkerArg *wa) {
    if (wa->local_q_len == 0) return;
    pthread_mutex_lock(&pool->mu);
    if (!pool->stop && pool->scanned < SF_MAX_SCAN_NODES &&
        pool->hits_total < SF_MAX_SEARCH_HITS) {
        if (pool->q_head == pool->q_tail) {
            pool->q_head = 0;
            pool->q_tail = 0;
        }
        size_t need = pool->q_tail + wa->local_q_len;
        if (need > pool->q_cap) {
            size_t ncap = pool->q_cap ? pool->q_cap * 2 : 256;
            while (ncap < need) ncap *= 2;
            pool->q = g_realloc(pool->q, ncap * sizeof(SfQueueItem));
            pool->q_cap = ncap;
        }
        memcpy(pool->q + pool->q_tail, wa->local_q, wa->local_q_len * sizeof(SfQueueItem));
        pool->q_tail += wa->local_q_len;
        if (wa->local_q_len == 1) {
            pthread_cond_signal(&pool->cv_work);
        } else {
            pthread_cond_broadcast(&pool->cv_work);
        }
    }
    pthread_mutex_unlock(&pool->mu);
    wa->local_q_len = 0;
}

static void *sf_search_worker(void *arg) {
    SfWorkerArg *wa = (SfWorkerArg *)arg;
    SfSearchPool *pool = wa->pool;
    uint64_t my_gen = 0;

    for (;;) {
        pthread_mutex_lock(&pool->mu);
        while (!pool->shutdown && pool->generation == my_gen) {
            pthread_cond_wait(&pool->cv_work, &pool->mu);
        }
        if (pool->shutdown) {
            pthread_mutex_unlock(&pool->mu);
            return NULL;
        }
        my_gen = pool->generation;
        bool inc_hidden = pool->include_hidden;
        pthread_mutex_unlock(&pool->mu);

        for (;;) {
            SfQueueItem qi;
            pthread_mutex_lock(&pool->mu);
            while (!pool->stop && pool->q_head == pool->q_tail) {
                if (pool->active_workers == 0) {
                    pool->stop = true;
                    pthread_cond_broadcast(&pool->cv_work);
                    break;
                }
                pthread_cond_wait(&pool->cv_work, &pool->mu);
            }
            if (pool->stop) {
                pool->workers_done++;
                if (pool->workers_done == pool->nworkers) {
                    pthread_cond_signal(&pool->cv_done);
                }
                pthread_mutex_unlock(&pool->mu);
                break;
            }
            qi = pool->q[pool->q_head++];
            if (pool->q_head == pool->q_tail) {
                pool->q_head = 0;
                pool->q_tail = 0;
            }
            pool->active_workers++;
            pthread_mutex_unlock(&pool->mu);

            DIR *dp = opendir(qi.dir_path);
            if (dp) {
                int local_scanned = 0;
                int local_hits = 0;
                bool has_prefix = (qi.rel_len > 0);
                struct dirent *de;

                while ((de = readdir(dp)) != NULL) {
                    const char *dname = de->d_name;
                    if (fm_is_dot_entry(dname)) continue;
                    if (!inc_hidden && dname[0] == '.') continue;

                    local_scanned++;
                    if ((local_scanned & 63) == 0) {
                        pthread_mutex_lock(&pool->mu);
                        pool->scanned += local_scanned;
                        pool->hits_total += local_hits;
                        bool abort_now = (pool->stop || pool->scanned >= SF_MAX_SCAN_NODES ||
                                          pool->hits_total >= SF_MAX_SEARCH_HITS);
                        if (abort_now) {
                            pool->stop = true;
                            pthread_cond_broadcast(&pool->cv_work);
                        }
                        pthread_mutex_unlock(&pool->mu);
                        local_scanned = 0;
                        local_hits = 0;
                        if (abort_now) break;
                    }

                    size_t nlen = strlen(dname);
                    char full[PATH_MAX];
                    size_t flen = 0;
                    bool full_ready = false;

                    bool is_dir = false;
                    bool is_symlink = false;
                    bool is_dir_target = false;
                    bool type_known = false;

#if defined(DT_DIR) && defined(DT_REG) && defined(DT_LNK)
                    if (de->d_type == DT_DIR) {
                        is_dir = true;
                        is_dir_target = true;
                        type_known = true;
                    } else if (de->d_type == DT_REG) {
                        type_known = true;
                    } else if (de->d_type == DT_LNK) {
                        is_symlink = true;
                        type_known = true;
                    }
#endif
                    if (!type_known) {
                        flen = fm_join_path_n(full, sizeof(full), qi.dir_path, qi.dir_len, dname, nlen);
                        full_ready = true;
                        struct stat lst;
                        if (lstat(full, &lst) != 0) continue;
                        is_dir = S_ISDIR(lst.st_mode);
                        is_symlink = S_ISLNK(lst.st_mode);
                        is_dir_target = is_dir;
                    }

                    char rel_buf[PATH_MAX];
                    const char *rel = dname;
                    size_t rlen = nlen;
                    size_t name_off = 0;
                    if (has_prefix) {
                        rlen = fm_join_path_n(rel_buf, sizeof(rel_buf), qi.rel_prefix, qi.rel_len, dname, nlen);
                        rel = rel_buf;
                        name_off = (rlen >= nlen) ? (rlen - nlen) : 0;
                    }

                    int sc = sf_fuzzy_score_entry_compiled(rel, rlen,
                                                           has_prefix ? (rel + name_off) : dname,
                                                           nlen, &pool->cq);
                    bool need_subdir = (is_dir && !is_symlink && qi.depth < SF_MAX_DEPTH_SEARCH);

                    if (sc > 0 || need_subdir) {
                        if (!full_ready) {
                            flen = fm_join_path_n(full, sizeof(full), qi.dir_path, qi.dir_len, dname, nlen);
                        }
                        if (sc > 0) {
                            char target_buf[PATH_MAX];
                            const char *link_target = NULL;
                            size_t link_len = 0;
                            if (is_symlink) {
                                ssize_t r = readlink(full, target_buf, sizeof(target_buf) - 1);
                                if (r > 0) {
                                    target_buf[r] = '\0';
                                    link_target = target_buf;
                                    link_len = (size_t)r;
                                }
                                struct stat tst;
                                if (stat(full, &tst) == 0 && S_ISDIR(tst.st_mode)) {
                                    is_dir_target = true;
                                }
                            }
                            uint8_t flags = 0;
                            if (is_dir) flags |= SF_RF_DIR;
                            if (is_dir_target) flags |= SF_RF_DIR_TARGET;
                            if (is_symlink) flags |= SF_RF_SYMLINK;
                            sf_worker_push_hit(wa, rel, rlen, name_off, full, flen,
                                               link_target, link_len, flags, sc);
                            local_hits++;
                        }
                        if (need_subdir) {
                            sf_worker_push_local_dir(wa, full, flen, rel, rlen, qi.depth + 1);
                            if (wa->local_q_len >= SF_LOCAL_Q_FLUSH) {
                                sf_pool_flush_local_q(pool, wa);
                            }
                        }
                    }
                }
                closedir(dp);

                if (wa->local_q_len > 0) {
                    sf_pool_flush_local_q(pool, wa);
                }

                if (local_scanned > 0 || local_hits > 0) {
                    pthread_mutex_lock(&pool->mu);
                    pool->scanned += local_scanned;
                    pool->hits_total += local_hits;
                    if (pool->scanned >= SF_MAX_SCAN_NODES || pool->hits_total >= SF_MAX_SEARCH_HITS) {
                        pool->stop = true;
                        pthread_cond_broadcast(&pool->cv_work);
                    }
                    pthread_mutex_unlock(&pool->mu);
                }
            }

            pthread_mutex_lock(&pool->mu);
            pool->active_workers--;
            if (pool->q_head == pool->q_tail && pool->active_workers == 0) {
                pool->stop = true;
                pthread_cond_broadcast(&pool->cv_work);
            }
            pthread_mutex_unlock(&pool->mu);
        }
    }
}

static uint32_t sf_hash_parent_name(const SfSNode *parent, const char *name, size_t nlen) {
    uint64_t h = (uint64_t)(uintptr_t)parent;
    h ^= h >> 33;
    h *= UINT64_C(0xff51afd7ed558ccd);
    uint32_t fnv = (uint32_t)(h ^ (h >> 32));
    for (size_t i = 0; i < nlen; i++) {
        fnv ^= (unsigned char)name[i];
        fnv *= 16777619u;
    }
    return fnv ? fnv : 1u;
}

static void sf_snodemap_reset(SfSNodeMap *m) {
    if (m->cap > 0) {
        memset(m->slots, 0, m->cap * sizeof(SfHashSlot));
    }
    m->len = 0;
}

static void sf_snodemap_grow(SfSNodeMap *m) {
    size_t ncap = m->cap ? m->cap * 2 : 512;
    SfHashSlot *nslots = g_malloc0(ncap * sizeof(SfHashSlot));
    size_t mask = ncap - 1;
    for (size_t i = 0; i < m->cap; i++) {
        if (m->slots[i].node) {
            size_t idx = m->slots[i].hash & mask;
            while (nslots[idx].node) idx = (idx + 1) & mask;
            nslots[idx] = m->slots[i];
        }
    }
    g_free(m->slots);
    m->slots = nslots;
    m->cap = ncap;
}

static SfSNode *sf_snodemap_find(const SfSNodeMap *m, const SfSNode *parent,
                                 const char *name, size_t nlen, uint32_t hash) {
    if (m->cap == 0) return NULL;
    size_t mask = m->cap - 1;
    size_t idx = hash & mask;
    while (m->slots[idx].node) {
        if (m->slots[idx].hash == hash && m->slots[idx].parent == parent) {
            const SfSNode *n = m->slots[idx].node;
            if (n->name_len == nlen && memcmp(n->name, name, nlen) == 0) {
                return m->slots[idx].node;
            }
        }
        idx = (idx + 1) & mask;
    }
    return NULL;
}

static void sf_snodemap_insert(SfSNodeMap *m, const SfSNode *parent, SfSNode *node, uint32_t hash) {
    if ((m->len + 1) * 4 >= m->cap * 3) {
        sf_snodemap_grow(m);
    }
    size_t mask = m->cap - 1;
    size_t idx = hash & mask;
    while (m->slots[idx].node) idx = (idx + 1) & mask;
    m->slots[idx].parent = parent;
    m->slots[idx].node = node;
    m->slots[idx].hash = hash;
    m->len++;
}

static SfSNode *sf_snode_new(FmArena *a, const char *name, uint32_t name_len,
                             const char *path, const char *link_target, uint8_t flags) {
    SfSNode *n = fm_arena_alloc(a, sizeof(SfSNode), _Alignof(SfSNode));
    n->name = name;
    n->path = path;
    n->link_target = link_target;
    n->first_child = NULL;
    n->next_sibling = NULL;
    n->sorted_children = NULL;
    n->name_len = name_len;
    n->child_len = 0;
    n->self_score = 0;
    n->best_score = 0;
    n->flags = flags;
    return n;
}

static int sf_cmp_snode(const void *a, const void *b) {
    const SfSNode *na = *(const SfSNode *const *)a;
    const SfSNode *nb = *(const SfSNode *const *)b;
    if (na->best_score != nb->best_score)
        return (nb->best_score > na->best_score) ? 1 : -1;
    return sf_cmp_utf8_ci(na->name, nb->name);
}

static void sf_snode_sort_rec(FmArena *a, SfSNode *n) {
    if (n->child_len == 0) {
        if (n->self_score > n->best_score) n->best_score = n->self_score;
        return;
    }
    SfSNode **arr = fm_arena_alloc(a, (size_t)n->child_len * sizeof(SfSNode *), _Alignof(SfSNode *));
    uint32_t idx = 0;
    for (SfSNode *c = n->first_child; c; c = c->next_sibling) {
        sf_snode_sort_rec(a, c);
        if (c->best_score > n->best_score) n->best_score = c->best_score;
        arr[idx++] = c;
    }
    if (n->self_score > n->best_score) n->best_score = n->self_score;
    if (n->child_len > 1) {
        qsort(arr, n->child_len, sizeof(SfSNode *), sf_cmp_snode);
    }
    n->sorted_children = arr;
}

static void sf_insert_search_hit(FmArena *a, SfSNodeMap *map, SfSNode *tree_root,
                                 const char *root_path, size_t root_len,
                                 const SfSearchHit *h) {
    SfSNode *cur = tree_root;
    char acc_path[PATH_MAX];
    size_t acc_len = root_len;
    if (acc_len >= sizeof(acc_path)) acc_len = sizeof(acc_path) - 1;
    memcpy(acc_path, root_path, acc_len);
    acc_path[acc_len] = '\0';

    const char *p = h->rel;
    const char *end = h->rel + h->rel_len;
    while (p < end) {
        const char *slash = memchr(p, '/', (size_t)(end - p));
        bool is_leaf = (slash == NULL);
        size_t seg_len = is_leaf ? (size_t)(end - p) : (size_t)(slash - p);

        if (acc_len == 1 && acc_path[0] == '/') {
            size_t copy = seg_len < sizeof(acc_path) - 2 ? seg_len : sizeof(acc_path) - 2;
            memcpy(acc_path + 1, p, copy);
            acc_len = 1 + copy;
            acc_path[acc_len] = '\0';
        } else {
            if (acc_len < sizeof(acc_path) - 1) acc_path[acc_len++] = '/';
            size_t rem = sizeof(acc_path) - 1 - acc_len;
            size_t copy = seg_len < rem ? seg_len : rem;
            memcpy(acc_path + acc_len, p, copy);
            acc_len += copy;
            acc_path[acc_len] = '\0';
        }

        uint32_t hash = sf_hash_parent_name(cur, p, seg_len);
        SfSNode *child = sf_snodemap_find(map, cur, p, seg_len, hash);
        if (!child) {
            if (is_leaf) {
                child = sf_snode_new(a, h->rel + h->name_off, (uint32_t)seg_len,
                                     h->path, h->link_target, h->flags);
            } else {
                const char *dname = fm_arena_strdup_n(a, p, seg_len);
                const char *dpath = fm_arena_strdup_n(a, acc_path, acc_len);
                child = sf_snode_new(a, dname, (uint32_t)seg_len,
                                     dpath, NULL, SF_RF_DIR | SF_RF_DIR_TARGET);
            }
            child->next_sibling = cur->first_child;
            cur->first_child = child;
            cur->child_len++;
            sf_snodemap_insert(map, cur, child, hash);
        }

        if (is_leaf) {
            if (h->score > child->self_score) child->self_score = h->score;
            if (h->score > child->best_score) child->best_score = h->score;
            break;
        }
        cur = child;
        p = slash + 1;
    }
}

static void sf_flatten_snode(BrootSearchCtx *ctx, const SfSNode *node, int depth, uint64_t mask) {
    for (uint32_t i = 0; i < node->child_len; i++) {
        const SfSNode *c = node->sorted_children[i];
        bool is_last = (i == node->child_len - 1);

        SfRow *r = sf_row_list_push(&ctx->rows);
        r->name = fm_arena_strdup_n(&ctx->row_arena, c->name, c->name_len);
        r->path = fm_arena_strdup(&ctx->row_arena, c->path);
        r->link_target = c->link_target ? fm_arena_strdup(&ctx->row_arena, c->link_target) : NULL;
        r->depth = (int16_t)depth;
        r->branch_mask = mask;
        r->score = c->self_score;
        r->flags = c->flags | (is_last ? SF_RF_LAST : 0);

        if ((c->flags & SF_RF_DIR) && !(c->flags & SF_RF_SYMLINK)) {
            if (c->child_len > 0) {
                uint64_t next_mask = mask;
                if (!is_last && depth < SF_MAX_DEPTH_BITS)
                    next_mask |= (UINT64_C(1) << depth);
                sf_flatten_snode(ctx, c, depth + 1, next_mask);
            } else if (sf_dir_has_children(c->path, ctx->include_hidden)) {
                r->flags |= SF_RF_HAS_MORE;
            }
        }
    }
}

static int sf_detect_worker_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 2) return 2;
    if (n > SF_MAX_WORKERS) return SF_MAX_WORKERS;
    return (int)n;
}

static void sf_pool_init(SfSearchPool *pool) {
    if (pool->initialized) return;
    int nw = sf_detect_worker_count();
    pool->nworkers = nw;
    pool->threads = g_malloc((size_t)nw * sizeof(pthread_t));
    pool->args = g_malloc0((size_t)nw * sizeof(SfWorkerArg));
    pool->q_cap = 256;
    pool->q = g_malloc(pool->q_cap * sizeof(SfQueueItem));
    pthread_mutex_init(&pool->mu, NULL);
    pthread_cond_init(&pool->cv_work, NULL);
    pthread_cond_init(&pool->cv_done, NULL);
    pool->shutdown = false;
    pool->generation = 0;

    int created = 0;
    for (int i = 0; i < nw; i++) {
        pool->args[i].pool = pool;
        if (pthread_create(&pool->threads[i], NULL, sf_search_worker, &pool->args[i]) == 0) {
            created++;
        }
    }
    pool->nworkers = created;
    pool->initialized = true;
}

static void sf_pool_destroy(SfSearchPool *pool) {
    if (!pool->initialized) return;
    pthread_mutex_lock(&pool->mu);
    pool->shutdown = true;
    pool->stop = true;
    pthread_cond_broadcast(&pool->cv_work);
    pthread_mutex_unlock(&pool->mu);

    for (int i = 0; i < pool->nworkers; i++) {
        pthread_join(pool->threads[i], NULL);
    }
    for (int i = 0; i < pool->nworkers; i++) {
        g_free(pool->args[i].hits);
        g_free(pool->args[i].local_q);
        fm_arena_free(&pool->args[i].arena);
    }
    g_free(pool->args);
    g_free(pool->threads);
    g_free(pool->q);
    g_free(pool->node_map.slots);
    fm_arena_free(&pool->tree_arena);
    pthread_cond_destroy(&pool->cv_done);
    pthread_cond_destroy(&pool->cv_work);
    pthread_mutex_destroy(&pool->mu);
    memset(pool, 0, sizeof(*pool));
}

static void sf_build_search_mt(BrootSearchCtx *ctx, const char *qonly) {
    SfSearchPool *pool = &ctx->pool;
    if (!pool->initialized) sf_pool_init(pool);
    if (pool->nworkers <= 0) return;

    for (int i = 0; i < pool->nworkers; i++) {
        pool->args[i].hits_len = 0;
        pool->args[i].local_q_len = 0;
        fm_arena_reset(&pool->args[i].arena);
    }

    size_t root_len = strlen(ctx->root);

    pthread_mutex_lock(&pool->mu);
    sf_compile_query(&pool->cq, qonly);
    pool->include_hidden = ctx->include_hidden;
    pool->q_head = 0;
    pool->q_tail = 1;
    pool->q[0].dir_path = ctx->root;
    pool->q[0].rel_prefix = "";
    pool->q[0].dir_len = (uint16_t)root_len;
    pool->q[0].rel_len = 0;
    pool->q[0].depth = 0;
    pool->active_workers = 0;
    pool->workers_done = 0;
    pool->scanned = 0;
    pool->hits_total = 0;
    pool->stop = false;
    pool->generation++;
    pthread_cond_broadcast(&pool->cv_work);

    while (pool->workers_done < pool->nworkers) {
        pthread_cond_wait(&pool->cv_done, &pool->mu);
    }
    pthread_mutex_unlock(&pool->mu);

    fm_arena_reset(&pool->tree_arena);
    sf_snodemap_reset(&pool->node_map);
    SfSNode *tree_root = sf_snode_new(&pool->tree_arena, ctx->root, (uint32_t)root_len,
                                      ctx->root, NULL, SF_RF_DIR | SF_RF_DIR_TARGET);

    for (int i = 0; i < pool->nworkers; i++) {
        SfWorkerArg *wa = &pool->args[i];
        for (size_t j = 0; j < wa->hits_len; j++) {
            sf_insert_search_hit(&pool->tree_arena, &pool->node_map,
                                 tree_root, ctx->root, root_len, &wa->hits[j]);
        }
    }

    if (tree_root->child_len > 0) {
        sf_snode_sort_rec(&pool->tree_arena, tree_root);
        sf_flatten_snode(ctx, tree_root, 0, 0);
    }
}

static void sf_gstring_append_escaped(GString *gs, const char *s, size_t len) {
    char *esc = g_markup_escape_text(s, (gssize)len);
    g_string_append(gs, esc);
    g_free(esc);
}

static void sf_append_name_markup(GString *gs, const char *name,
                                  const char *base_color, const char *query) {
    if (!query || !*query) {
        g_string_append_printf(gs, "<span foreground='%s'>", base_color);
        sf_gstring_append_escaped(gs, name, strlen(name));
        g_string_append(gs, "</span>");
        return;
    }

    bool case_sens = sf_query_is_case_sensitive(query);
    size_t match_bytes = 0;
    const char *sub = sf_find_substr_smart(name, query, case_sens, &match_bytes);
    if (sub) {
        size_t pre = (size_t)(sub - name);
        if (pre > 0) {
            g_string_append_printf(gs, "<span foreground='%s'>", base_color);
            sf_gstring_append_escaped(gs, name, pre);
            g_string_append(gs, "</span>");
        }
        g_string_append(gs, "<span foreground='#ffd166' weight='bold'>");
        sf_gstring_append_escaped(gs, sub, match_bytes);
        g_string_append(gs, "</span>");
        const char *rest = sub + match_bytes;
        if (*rest) {
            g_string_append_printf(gs, "<span foreground='%s'>", base_color);
            sf_gstring_append_escaped(gs, rest, strlen(rest));
            g_string_append(gs, "</span>");
        }
        return;
    }

    const char *q = query;
    while (*q && sf_is_sep_char(*q)) q++;
    for (const char *p = name; *p; ) {
        size_t sp = 1, sq = 1;
        uint32_t cp = sf_utf8_decode(p, &sp);
        uint32_t cq = *q ? sf_utf8_decode(q, &sq) : 0;
        if (*q && sf_cp_eq(cp, cq, case_sens)) {
            g_string_append(gs, "<span foreground='#ffd166' weight='bold'>");
            sf_gstring_append_escaped(gs, p, sp);
            g_string_append(gs, "</span>");
            q += sq;
            while (*q && sf_is_sep_char(*q)) q++;
        } else {
            g_string_append_printf(gs, "<span foreground='%s'>", base_color);
            sf_gstring_append_escaped(gs, p, sp);
            g_string_append(gs, "</span>");
        }
        p += sp;
    }
}

static void sf_rebuild_and_render(BrootSearchCtx *ctx) {
    if (!ctx || ctx->closed || !ctx->store) return;

    const char *raw_q = gtk_entry_get_text(GTK_ENTRY(ctx->entry));
    if (!raw_q) raw_q = "";
    while (*raw_q == ' ') raw_q++;

    ctx->rows.len = 0;
    fm_arena_reset(&ctx->row_arena);

    SfRow *root = sf_row_list_push(&ctx->rows);
    root->name = fm_arena_strdup(&ctx->row_arena, ctx->root);
    root->path = fm_arena_strdup(&ctx->row_arena, ctx->root);
    root->flags = SF_RF_DIR | SF_RF_DIR_TARGET | SF_RF_ROOT;
    root->depth = -1;

    bool has_query = (raw_q[0] != '\0');
    if (!has_query) {
        sf_build_browse_dir(ctx, ctx->root, 0, 0, 0);
    } else {
        sf_build_search_mt(ctx, raw_q);
    }

    gtk_label_set_text(GTK_LABEL(ctx->root_lbl), ctx->root);

    GtkAdjustment *vadj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(ctx->tree_view));
    gdouble saved_scroll = vadj ? gtk_adjustment_get_value(vadj) : 0.0;

    gtk_list_store_clear(ctx->store);
    GString *gs = g_string_sized_new(256);
    int best_idx = 0;
    int best_score = 0;

    for (size_t i = 0; i < ctx->rows.len; i++) {
        const SfRow *r = &ctx->rows.items[i];
        if (has_query && i > 0 && r->score > best_score) {
            best_score = r->score;
            best_idx = (int)i;
        }

        g_string_truncate(gs, 0);
        if (r->flags & SF_RF_ROOT) {
            g_string_append(gs, "<span foreground='#ffab70' weight='bold'>");
            sf_gstring_append_escaped(gs, r->name, strlen(r->name));
            g_string_append(gs, "</span>");
        } else {
            g_string_append(gs, "<span foreground='#8b949e'>");
            for (int d = 0; d < r->depth; d++) {
                if (d < SF_MAX_DEPTH_BITS && (r->branch_mask & (UINT64_C(1) << d))) {
                    g_string_append(gs, "│   ");
                } else {
                    g_string_append(gs, "    ");
                }
            }
            g_string_append(gs, (r->flags & SF_RF_LAST) ? "└── " : "├── ");
            g_string_append(gs, "</span>");

            if (r->flags & SF_RF_UNLISTED) {
                g_string_append(gs, "<span foreground='#9aa3ad'>");
                sf_gstring_append_escaped(gs, r->name, strlen(r->name));
                g_string_append(gs, "</span>");
            } else if (r->flags & SF_RF_SYMLINK) {
                sf_append_name_markup(gs, r->name, "#f28ab2",
                                      (r->score > 0 ? raw_q : NULL));
                if (r->link_target) {
                    g_string_append(gs, "<span foreground='#f28ab2'> -&gt; </span>");
                    g_string_append(gs, "<span foreground='#b8a9a2'>");
                    sf_gstring_append_escaped(gs, r->link_target, strlen(r->link_target));
                    g_string_append(gs, "</span>");
                }
            } else if (r->flags & SF_RF_DIR) {
                sf_append_name_markup(gs, r->name, "#ffb48a",
                                      (r->score > 0 ? raw_q : NULL));
                if (r->flags & SF_RF_HAS_MORE) {
                    g_string_append(gs, "<span foreground='#9aa3ad'> ..</span>");
                }
            } else {
                sf_append_name_markup(gs, r->name, "#ece6dc",
                                      (r->score > 0 ? raw_q : NULL));
            }
        }

        GdkPixbuf *pix = NULL;
        if (!(r->flags & SF_RF_UNLISTED)) {
            pix = get_cached_icon_by_ext((r->flags & SF_RF_DIR_TARGET) != 0, r->name, 16);
        }

        GtkTreeIter iter;
        gtk_list_store_append(ctx->store, &iter);
        gtk_list_store_set(ctx->store, &iter,
                           BR_COL_ICON, pix,
                           BR_COL_MARKUP, gs->str,
                           BR_COL_FULL_PATH, r->path,
                           BR_COL_FLAGS, (guint)r->flags,
                           -1);
        if (pix) g_object_unref(pix);
    }
    g_string_free(gs, TRUE);

    if (ctx->rows.len > 0) {
        GtkTreePath *p = gtk_tree_path_new_from_indices(best_idx, -1);
        GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(ctx->tree_view));
        gtk_tree_selection_select_path(sel, p);
        gtk_tree_path_free(p);
    }
    if (vadj && saved_scroll > 0.0) {
        gdouble upper = gtk_adjustment_get_upper(vadj);
        gdouble page = gtk_adjustment_get_page_size(vadj);
        gdouble max_val = (upper > page) ? (upper - page) : 0.0;
        gtk_adjustment_set_value(vadj, saved_scroll <= max_val ? saved_scroll : max_val);
    }

    char status_buf[160];
    if (!has_query) {
        size_t cnt = ctx->rows.len > 0 ? ctx->rows.len - 1 : 0;
        snprintf(status_buf, sizeof(status_buf), "Browse mode — %zu items", cnt);
    } else {
        size_t hits = (size_t)ctx->pool.hits_total;
        int scanned = ctx->pool.scanned;
        snprintf(status_buf, sizeof(status_buf), "%zu matches (%d scanned%s)",
                 hits, scanned, scanned >= SF_MAX_SCAN_NODES ? ", capped" : "");
    }
    gtk_label_set_text(GTK_LABEL(ctx->status_lbl), status_buf);
}

static void sf_hist_push(BrootSearchCtx *ctx, const char *path) {
    if (ctx->hist_len > 0 && strcmp(ctx->hist[ctx->hist_len - 1], path) == 0)
        return;
    if (ctx->hist_len == ctx->hist_cap) {
        ctx->hist_cap = ctx->hist_cap ? ctx->hist_cap * 2 : 16;
        ctx->hist = g_realloc(ctx->hist, ctx->hist_cap * sizeof(char *));
    }
    ctx->hist[ctx->hist_len++] = g_strdup(path);
}

static void sf_chdir_to(BrootSearchCtx *ctx, const char *path, bool record_history) {
    char resolved[PATH_MAX];
    if (!realpath(path, resolved)) return;
    struct stat st;
    if (stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode)) return;

    if (record_history && strcmp(ctx->root, resolved) != 0) {
        sf_hist_push(ctx, ctx->root);
    }
    snprintf(ctx->root, sizeof(ctx->root), "%s", resolved);
    gtk_entry_set_text(GTK_ENTRY(ctx->entry), "");
    sf_rebuild_and_render(ctx);
}

static void sf_go_parent(BrootSearchCtx *ctx) {
    if (strcmp(ctx->root, "/") == 0) return;
    char parent[PATH_MAX];
    snprintf(parent, sizeof(parent), "%s", ctx->root);
    char *slash = strrchr(parent, '/');
    if (!slash) return;
    if (slash == parent) parent[1] = '\0';
    else *slash = '\0';
    sf_chdir_to(ctx, parent, false);
}

static bool sf_go_back(BrootSearchCtx *ctx) {
    if (ctx->hist_len == 0) return false;
    char *prev = ctx->hist[--ctx->hist_len];
    sf_chdir_to(ctx, prev, false);
    g_free(prev);
    return true;
}

static gboolean on_broot_debounce(gpointer data) {
    BrootSearchCtx *ctx = data;
    ctx->debounce_id = 0;
    if (!ctx->closed) {
        sf_rebuild_and_render(ctx);
    }
    return G_SOURCE_REMOVE;
}

static void on_broot_entry_changed(GtkEditable *ed, gpointer data) {
    (void)ed;
    BrootSearchCtx *ctx = data;
    if (ctx->debounce_id > 0) {
        g_source_remove(ctx->debounce_id);
        ctx->debounce_id = 0;
    }
    ctx->debounce_id = g_timeout_add(25, on_broot_debounce, ctx);
}

static void on_broot_hidden_toggled(GtkToggleButton *btn, gpointer data) {
    BrootSearchCtx *ctx = data;
    ctx->include_hidden = gtk_toggle_button_get_active(btn);
    sf_rebuild_and_render(ctx);
}

static void broot_activate_selected(BrootSearchCtx *ctx, gboolean reveal_only) {
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(ctx->tree_view));
    GtkTreeModel *model = NULL;
    GtkTreeIter iter;
    if (!gtk_tree_selection_get_selected(sel, &model, &iter)) return;

    char *full_path = NULL;
    guint flags = 0;
    gtk_tree_model_get(model, &iter,
                       BR_COL_FULL_PATH, &full_path,
                       BR_COL_FLAGS, &flags,
                       -1);
    if (!full_path) return;

    if (reveal_only) {
        gboolean is_dir = (flags & (SF_RF_DIR_TARGET | SF_RF_ROOT | SF_RF_UNLISTED)) != 0;
        gtk_dialog_response(GTK_DIALOG(ctx->dialog), GTK_RESPONSE_CLOSE);
        if (is_dir) {
            navigate_to(full_path, TRUE);
        } else {
            char *parent = g_path_get_dirname(full_path);
            navigate_and_select(parent, full_path);
            g_free(parent);
        }
        g_free(full_path);
        return;
    }

    if (flags & SF_RF_ROOT) {
        sf_go_parent(ctx);
        g_free(full_path);
        return;
    }
    if (flags & (SF_RF_UNLISTED | SF_RF_DIR_TARGET)) {
        sf_chdir_to(ctx, full_path, true);
        g_free(full_path);
        return;
    }

    gtk_dialog_response(GTK_DIALOG(ctx->dialog), GTK_RESPONSE_CLOSE);
    open_file_or_binary(full_path);
    g_free(full_path);
}

static void on_broot_row_activated(GtkTreeView *tv, GtkTreePath *path, GtkTreeViewColumn *col, gpointer data) {
    (void)tv; (void)path; (void)col;
    broot_activate_selected((BrootSearchCtx *)data, FALSE);
}

static guint translate_ctrl_hjkl_to_arrow(GdkEventKey *ev) {
    GdkModifierType mods = ev->state & gtk_accelerator_get_default_mod_mask();
    if ((mods & GDK_CONTROL_MASK) && !(mods & (GDK_MOD1_MASK | GDK_SUPER_MASK | GDK_SHIFT_MASK))) {
        guint kv = gdk_keyval_to_lower(ev->keyval);
        if (kv == GDK_KEY_h || kv == GDK_KEY_Cyrillic_er) return GDK_KEY_Left;
        if (kv == GDK_KEY_j || kv == GDK_KEY_Cyrillic_o)  return GDK_KEY_Down;
        if (kv == GDK_KEY_k || kv == GDK_KEY_Cyrillic_el) return GDK_KEY_Up;
        if (kv == GDK_KEY_l || kv == GDK_KEY_Cyrillic_de) return GDK_KEY_Right;
    }
    return 0;
}

static void dispatch_arrow_to_widget(GtkWidget *widget, guint arrow) {
    if (!widget || !GTK_IS_WIDGET(widget)) return;
    gboolean activated = gtk_bindings_activate(G_OBJECT(widget), arrow, 0);

    if (!activated) {
        if (GTK_IS_TREE_VIEW(widget)) {
            gboolean handled = FALSE;
            if (arrow == GDK_KEY_Up || arrow == GDK_KEY_Down) {
                g_signal_emit_by_name(widget, "move-cursor", GTK_MOVEMENT_DISPLAY_LINES,
                                      (arrow == GDK_KEY_Down) ? 1 : -1, &handled);
            } else {
                g_signal_emit_by_name(widget, "move-cursor", GTK_MOVEMENT_VISUAL_POSITIONS,
                                      (arrow == GDK_KEY_Right) ? 1 : -1, &handled);
            }
        } else if (GTK_IS_ICON_VIEW(widget)) {
            gboolean handled = FALSE;
            if (arrow == GDK_KEY_Up || arrow == GDK_KEY_Down) {
                g_signal_emit_by_name(widget, "move-cursor", GTK_MOVEMENT_DISPLAY_LINES,
                                      (arrow == GDK_KEY_Down) ? 1 : -1, &handled);
            } else {
                g_signal_emit_by_name(widget, "move-cursor", GTK_MOVEMENT_VISUAL_POSITIONS,
                                      (arrow == GDK_KEY_Right) ? 1 : -1, &handled);
            }
        } else if (GTK_IS_ENTRY(widget)) {
            if (arrow == GDK_KEY_Left || arrow == GDK_KEY_Right) {
                g_signal_emit_by_name(widget, "move-cursor", GTK_MOVEMENT_VISUAL_POSITIONS,
                                      (arrow == GDK_KEY_Right) ? 1 : -1, FALSE);
            }
        }
    }

    if (GTK_IS_ICON_VIEW(widget)) {
        GtkTreePath *cpath = NULL;
        if (gtk_icon_view_get_cursor(GTK_ICON_VIEW(widget), &cpath, NULL) && cpath) {
            gtk_icon_view_unselect_all(GTK_ICON_VIEW(widget));
            gtk_icon_view_select_path(GTK_ICON_VIEW(widget), cpath);
            gtk_icon_view_scroll_to_path(GTK_ICON_VIEW(widget), cpath, FALSE, 0, 0);
            gtk_tree_path_free(cpath);
        }
    } else if (GTK_IS_TREE_VIEW(widget)) {
        GtkTreePath *cpath = NULL;
        gtk_tree_view_get_cursor(GTK_TREE_VIEW(widget), &cpath, NULL);
        if (cpath) {
            GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(widget));
            gtk_tree_selection_unselect_all(sel);
            gtk_tree_selection_select_path(sel, cpath);
            gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(widget), cpath, NULL, FALSE, 0, 0);
            gtk_tree_path_free(cpath);
        }
    }
}

static gboolean on_broot_key_press(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    BrootSearchCtx *ctx = data;

    if (ev->keyval == GDK_KEY_Escape) {
        gtk_dialog_response(GTK_DIALOG(ctx->dialog), GTK_RESPONSE_CLOSE);
        return TRUE;
    }

    if (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) {
        gboolean ctrl = (ev->state & GDK_CONTROL_MASK) != 0;
        broot_activate_selected(ctx, ctrl);
        return TRUE;
    }

    const char *txt = gtk_entry_get_text(GTK_ENTRY(ctx->entry));
    gboolean entry_empty = (!txt || txt[0] == '\0');

    guint arrow = translate_ctrl_hjkl_to_arrow(ev);
    if (arrow == GDK_KEY_Left) {
        if (entry_empty) {
            if (!sf_go_back(ctx)) sf_go_parent(ctx);
            return TRUE;
        }
        dispatch_arrow_to_widget(ctx->entry, arrow);
        return TRUE;
    }
    if (arrow == GDK_KEY_Right) {
        if (entry_empty) {
            GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(ctx->tree_view));
            GtkTreeModel *model = NULL;
            GtkTreeIter iter;
            if (gtk_tree_selection_get_selected(sel, &model, &iter)) {
                char *fp = NULL;
                guint flags = 0;
                gtk_tree_model_get(model, &iter, BR_COL_FULL_PATH, &fp, BR_COL_FLAGS, &flags, -1);
                if (fp && (flags & (SF_RF_DIR_TARGET | SF_RF_UNLISTED)) && !(flags & SF_RF_ROOT)) {
                    sf_chdir_to(ctx, fp, true);
                }
                g_free(fp);
            }
            return TRUE;
        }
        dispatch_arrow_to_widget(ctx->entry, arrow);
        return TRUE;
    }

    if (ev->keyval == GDK_KEY_BackSpace && entry_empty) {
        if (!sf_go_back(ctx)) sf_go_parent(ctx);
        return TRUE;
    }

    guint nav_key = (arrow == GDK_KEY_Up || arrow == GDK_KEY_Down) ? arrow : ev->keyval;
    if (nav_key == GDK_KEY_Up || nav_key == GDK_KEY_Down) {
        GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(ctx->tree_view));
        GtkTreeModel *model = GTK_TREE_MODEL(ctx->store);
        GtkTreeIter iter;
        GtkTreePath *path = NULL;

        if (gtk_tree_selection_get_selected(sel, NULL, &iter)) {
            path = gtk_tree_model_get_path(model, &iter);
            if (nav_key == GDK_KEY_Down) {
                gtk_tree_path_next(path);
            } else {
                gtk_tree_path_prev(path);
            }
            if (gtk_tree_model_get_iter(model, &iter, path)) {
                gtk_tree_selection_select_path(sel, path);
                gtk_tree_view_set_cursor(GTK_TREE_VIEW(ctx->tree_view), path, NULL, FALSE);
                gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(ctx->tree_view), path, NULL, FALSE, 0, 0);
            }
            gtk_tree_path_free(path);
        }
        return TRUE;
    }

    return FALSE;
}

static void open_broot_search_dialog(void) {
    char *search_root = is_in_trash() ? get_local_trash_files_dir() : g_strdup(app.current_dir);
    if (!search_root || !g_file_test(search_root, G_FILE_TEST_IS_DIR)) {
        g_free(search_root);
        set_status("Cannot search in this location");
        return;
    }

    BrootSearchCtx *ctx = g_new0(BrootSearchCtx, 1);
    if (!realpath(search_root, ctx->root)) {
        snprintf(ctx->root, sizeof(ctx->root), "%s", search_root);
    }
    g_free(search_root);
    ctx->include_hidden = app.show_hidden;

    char *title = g_strdup_printf("Search (sf) — %s", is_in_trash() ? "Trash" : ctx->root);
    ctx->dialog = gtk_dialog_new();
    gtk_window_set_transient_for(GTK_WINDOW(ctx->dialog), GTK_WINDOW(app.window));
    gtk_window_set_modal(GTK_WINDOW(ctx->dialog), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(ctx->dialog), TRUE);
    gtk_window_set_title(GTK_WINDOW(ctx->dialog), title);
    gtk_window_set_default_size(GTK_WINDOW(ctx->dialog), 780, 540);
    g_free(title);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(ctx->dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 10);
    gtk_box_set_spacing(GTK_BOX(content), 8);

    GtkWidget *top_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    ctx->entry = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(ctx->entry), "Fuzzy tree search (use / for path)...");
    ctx->hidden_chk = gtk_check_button_new_with_label("Hidden");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ctx->hidden_chk), ctx->include_hidden);

    gtk_box_pack_start(GTK_BOX(top_box), ctx->entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(top_box), ctx->hidden_chk, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), top_box, FALSE, FALSE, 0);

    ctx->root_lbl = gtk_label_new(ctx->root);
    gtk_label_set_ellipsize(GTK_LABEL(ctx->root_lbl), PANGO_ELLIPSIZE_START);
    gtk_label_set_xalign(GTK_LABEL(ctx->root_lbl), 0.0f);
    gtk_box_pack_start(GTK_BOX(content), ctx->root_lbl, FALSE, FALSE, 0);

    ctx->store = gtk_list_store_new(BR_NUM_COLS, GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_UINT);
    ctx->tree_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(ctx->store));
    gtk_tree_view_set_enable_search(GTK_TREE_VIEW(ctx->tree_view), FALSE);
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(ctx->tree_view), FALSE);

    GtkCellRenderer *r_icon = gtk_cell_renderer_pixbuf_new();
    GtkCellRenderer *r_text = gtk_cell_renderer_text_new();
    g_object_set(r_text, "ellipsize", PANGO_ELLIPSIZE_END, "font", "Monospace 10", NULL);
    GtkTreeViewColumn *col_tree = gtk_tree_view_column_new();
    gtk_tree_view_column_set_expand(col_tree, TRUE);
    gtk_tree_view_column_pack_start(col_tree, r_icon, FALSE);
    gtk_tree_view_column_pack_start(col_tree, r_text, TRUE);
    gtk_tree_view_column_add_attribute(col_tree, r_icon, "pixbuf", BR_COL_ICON);
    gtk_tree_view_column_add_attribute(col_tree, r_text, "markup", BR_COL_MARKUP);
    gtk_tree_view_append_column(GTK_TREE_VIEW(ctx->tree_view), col_tree);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll), FALSE);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), FALSE);
    gtk_container_add(GTK_CONTAINER(scroll), ctx->tree_view);
    gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 0);

    GtkWidget *bot_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    ctx->status_lbl = gtk_label_new("Browse mode");
    gtk_widget_set_halign(ctx->status_lbl, GTK_ALIGN_START);
    GtkWidget *hint_lbl = gtk_label_new("Enter: Enter/Open  |  Ctrl+Enter: Reveal in FM  |  Esc: Close");
    gtk_widget_set_halign(hint_lbl, GTK_ALIGN_END);
    gtk_box_pack_start(GTK_BOX(bot_box), ctx->status_lbl, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(bot_box), hint_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), bot_box, FALSE, FALSE, 0);

    g_signal_connect(ctx->entry, "changed", G_CALLBACK(on_broot_entry_changed), ctx);
    g_signal_connect(ctx->hidden_chk, "toggled", G_CALLBACK(on_broot_hidden_toggled), ctx);
    g_signal_connect(ctx->tree_view, "row-activated", G_CALLBACK(on_broot_row_activated), ctx);
    g_signal_connect(ctx->dialog, "key-press-event", G_CALLBACK(on_broot_key_press), ctx);

    sf_rebuild_and_render(ctx);

    gtk_widget_show_all(ctx->dialog);
    gtk_widget_grab_focus(ctx->entry);
    gtk_dialog_run(GTK_DIALOG(ctx->dialog));

    ctx->closed = TRUE;
    if (ctx->debounce_id > 0) {
        g_source_remove(ctx->debounce_id);
        ctx->debounce_id = 0;
    }
    sf_pool_destroy(&ctx->pool);
    for (size_t i = 0; i < ctx->hist_len; i++) g_free(ctx->hist[i]);
    g_free(ctx->hist);
    g_free(ctx->rows.items);
    fm_arena_free(&ctx->row_arena);
    gtk_widget_destroy(ctx->dialog);
    g_free(ctx);
}

enum {
    RG_COL_FILE,
    RG_COL_LINE,
    RG_COL_MATCH_MARKUP,
    RG_COL_FULL_PATH,
    RG_NUM_COLS
};

typedef struct {
    char *rel_file;
    char *line_str;
    char *match_markup;
    char *full_path;
} RgResultItem;

typedef struct {
    gint ref_count;
    GtkWidget *dialog;
    GtkWidget *entry;
    GtkWidget *case_chk;
    GtkWidget *regex_chk;
    GtkWidget *hidden_chk;
    GtkWidget *tree_view;
    GtkListStore *store;
    GtkWidget *status_lbl;

    char *root_dir;
    guint debounce_id;
    guint search_gen;

    GCancellable *cancellable;
    GPid rg_pid;
    pthread_mutex_t lock;
    gboolean closed;
} RgSearchCtx;

typedef struct {
    RgSearchCtx *ctx;
    guint gen;
    GPtrArray *items;
    char *error_msg;
    gboolean is_first_batch;
    gboolean is_final;
    guint total_so_far;
} RgBatchUpdate;

static void free_rg_result_item(gpointer data) {
    RgResultItem *it = data;
    if (!it) return;
    g_free(it->rel_file);
    g_free(it->line_str);
    g_free(it->match_markup);
    g_free(it->full_path);
    g_free(it);
}

static RgSearchCtx *rg_ctx_ref(RgSearchCtx *ctx) {
    if (ctx) g_atomic_int_inc(&ctx->ref_count);
    return ctx;
}

static void rg_ctx_unref(RgSearchCtx *ctx) {
    if (!ctx) return;
    if (g_atomic_int_dec_and_test(&ctx->ref_count)) {
        if (ctx->cancellable) g_object_unref(ctx->cancellable);
        pthread_mutex_destroy(&ctx->lock);
        g_free(ctx->root_dir);
        g_free(ctx);
    }
}

static char *highlight_rg_line(const char *line_text, const char *query, gboolean case_sensitive, gboolean is_regex) {
    if (!line_text) return g_strdup("");

    const char *trimmed = line_text;
    while (*trimmed == ' ' || *trimmed == '\t') trimmed++;

    if (!query || !*query || is_regex) {
        return g_markup_escape_text(trimmed, -1);
    }

    GString *out = g_string_sized_new(strlen(trimmed) + 64);
    size_t qlen = strlen(query);
    const char *p = trimmed;

    while (*p) {
        const char *hit = case_sensitive ? strstr(p, query) : strcasestr(p, query);
        if (!hit) {
            append_markup_escaped_n(out, p, strlen(p));
            break;
        }
        if (hit > p) {
            append_markup_escaped_n(out, p, (size_t)(hit - p));
        }
        g_string_append(out, "<span foreground=\"#d87a7a\" weight=\"bold\">");
        append_markup_escaped_n(out, hit, qlen);
        g_string_append(out, "</span>");
        p = hit + qlen;
    }

    return g_string_free(out, FALSE);
}

static gboolean apply_rg_results_idle(gpointer data) {
    RgBatchUpdate *upd = data;
    RgSearchCtx *ctx = upd->ctx;

    if (!ctx->closed && upd->gen == ctx->search_gen && ctx->store && GTK_IS_LIST_STORE(ctx->store)) {
        if (upd->is_first_batch) {
            gtk_list_store_clear(ctx->store);
        }

        if (upd->error_msg) {
            gtk_label_set_text(GTK_LABEL(ctx->status_lbl), upd->error_msg);
        } else {
            guint count = upd->items ? upd->items->len : 0;
            for (guint i = 0; i < count; i++) {
                RgResultItem *it = g_ptr_array_index(upd->items, i);
                GtkTreeIter iter;
                gtk_list_store_insert_with_values(ctx->store, &iter, -1,
                                                  RG_COL_FILE, it->rel_file,
                                                  RG_COL_LINE, it->line_str,
                                                  RG_COL_MATCH_MARKUP, it->match_markup,
                                                  RG_COL_FULL_PATH, it->full_path,
                                                  -1);
            }

            if (upd->is_first_batch && count > 0) {
                GtkTreeIter first;
                if (gtk_tree_model_get_iter_first(GTK_TREE_MODEL(ctx->store), &first)) {
                    GtkTreePath *p = gtk_tree_model_get_path(GTK_TREE_MODEL(ctx->store), &first);
                    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(ctx->tree_view));
                    gtk_tree_selection_select_path(sel, p);
                    gtk_tree_view_set_cursor(GTK_TREE_VIEW(ctx->tree_view), p, NULL, FALSE);
                    gtk_tree_path_free(p);
                }
            }

            char buf[128];
            if (upd->is_final) {
                snprintf(buf, sizeof(buf), "Matches: %u%s", upd->total_so_far,
                         upd->total_so_far >= 1500 ? " (limit reached)" : "");
            } else {
                snprintf(buf, sizeof(buf), "Searching... (%u matches)", upd->total_so_far);
            }
            gtk_label_set_text(GTK_LABEL(ctx->status_lbl), buf);
        }
    }

    if (upd->items) g_ptr_array_free(upd->items, TRUE);
    g_free(upd->error_msg);
    rg_ctx_unref(ctx);
    g_free(upd);
    return G_SOURCE_REMOVE;
}

typedef struct {
    RgSearchCtx *ctx;
    guint gen;
    char *query;
    char *root_dir;
    gboolean case_sensitive;
    gboolean is_regex;
    gboolean include_hidden;
    GCancellable *cancel;
} RgWorkerArgs;

static gpointer rg_worker_thread(gpointer data) {
    RgWorkerArgs *args = data;
    RgSearchCtx *ctx = args->ctx;

    GPtrArray *argv_arr = g_ptr_array_new();
    g_ptr_array_add(argv_arr, g_strdup("rg"));
    g_ptr_array_add(argv_arr, g_strdup("--null"));
    g_ptr_array_add(argv_arr, g_strdup("--with-filename"));
    g_ptr_array_add(argv_arr, g_strdup("--line-number"));
    g_ptr_array_add(argv_arr, g_strdup("--no-heading"));
    g_ptr_array_add(argv_arr, g_strdup("--color=never"));
    g_ptr_array_add(argv_arr, g_strdup("--max-count=50"));
    g_ptr_array_add(argv_arr, g_strdup("--max-filesize=10M"));
    if (!args->case_sensitive) g_ptr_array_add(argv_arr, g_strdup("-i"));
    if (!args->is_regex) g_ptr_array_add(argv_arr, g_strdup("-F"));
    if (args->include_hidden) g_ptr_array_add(argv_arr, g_strdup("--hidden"));
    g_ptr_array_add(argv_arr, g_strdup("--"));
    g_ptr_array_add(argv_arr, g_strdup(args->query));
    g_ptr_array_add(argv_arr, g_strdup("."));
    g_ptr_array_add(argv_arr, NULL);

    gchar **argv = (gchar **)g_ptr_array_free(argv_arr, FALSE);
    GPid pid = 0;
    gint out_fd = -1;
    GError *err = NULL;

    if (!g_spawn_async_with_pipes(args->root_dir, argv, NULL,
                                  G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD,
                                  NULL, NULL, &pid, NULL, &out_fd, NULL, &err)) {
        RgBatchUpdate *upd = g_new0(RgBatchUpdate, 1);
        upd->ctx = rg_ctx_ref(ctx);
        upd->gen = args->gen;
        upd->is_first_batch = TRUE;
        upd->is_final = TRUE;
        if (err && g_error_matches(err, G_SPAWN_ERROR, G_SPAWN_ERROR_NOENT)) {
            upd->error_msg = g_strdup("ripgrep (rg) is not installed or not found in PATH");
        } else {
            upd->error_msg = g_strdup_printf("rg error: %s", err ? err->message : "unknown");
        }
        if (err) g_error_free(err);
        g_strfreev(argv);
        g_idle_add(apply_rg_results_idle, upd);
        g_object_unref(args->cancel);
        rg_ctx_unref(ctx);
        g_free(args->query);
        g_free(args->root_dir);
        g_free(args);
        return NULL;
    }

    g_strfreev(argv);

    pthread_mutex_lock(&ctx->lock);
    if (g_cancellable_is_cancelled(args->cancel) || ctx->closed || args->gen != ctx->search_gen) {
        kill(pid, SIGTERM);
    } else {
        ctx->rg_pid = pid;
    }
    pthread_mutex_unlock(&ctx->lock);

    GPtrArray *batch = g_ptr_array_new_with_free_func(free_rg_result_item);
    guint total_count = 0;
    gboolean first_batch = TRUE;
    gint64 last_flush = g_get_monotonic_time();

    FILE *fp = fdopen(out_fd, "r");
    if (fp) {
        char *line = NULL;
        size_t cap = 0;
        ssize_t nread;
        while ((nread = getline(&line, &cap, fp)) > 0) {
            if (g_cancellable_is_cancelled(args->cancel)) break;
            if (total_count >= 1500) break;

            if (line[nread - 1] == '\n') {
                line[nread - 1] = '\0';
                nread--;
            }

            char *nul = memchr(line, '\0', (size_t)nread);
            if (!nul) continue;
            const char *rel_file = line;
            if (g_str_has_prefix(rel_file, "./")) rel_file += 2;

            char *rest = nul + 1;
            char *colon = strchr(rest, ':');
            if (!colon) continue;
            *colon = '\0';
            const char *line_num = rest;
            const char *match_text = colon + 1;

            RgResultItem *it = g_new0(RgResultItem, 1);
            it->rel_file = g_strdup(rel_file);
            it->line_str = g_strdup(line_num);
            it->match_markup = highlight_rg_line(match_text, args->query, args->case_sensitive, args->is_regex);
            it->full_path = g_build_filename(args->root_dir, rel_file, NULL);
            g_ptr_array_add(batch, it);
            total_count++;

            gint64 now = g_get_monotonic_time();
            if (batch->len >= 100 || (now - last_flush) >= 80000) {
                RgBatchUpdate *upd = g_new0(RgBatchUpdate, 1);
                upd->ctx = rg_ctx_ref(ctx);
                upd->gen = args->gen;
                upd->items = batch;
                upd->is_first_batch = first_batch;
                upd->is_final = FALSE;
                upd->total_so_far = total_count;
                g_idle_add(apply_rg_results_idle, upd);

                batch = g_ptr_array_new_with_free_func(free_rg_result_item);
                first_batch = FALSE;
                last_flush = now;
            }
        }
        free(line);
        fclose(fp);
    } else {
        close(out_fd);
    }

    pthread_mutex_lock(&ctx->lock);
    if (ctx->rg_pid == pid) ctx->rg_pid = 0;
    pthread_mutex_unlock(&ctx->lock);

    if (g_cancellable_is_cancelled(args->cancel) || total_count >= 1500) {
        kill(pid, SIGTERM);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    g_spawn_close_pid(pid);

    if (!g_cancellable_is_cancelled(args->cancel)) {
        RgBatchUpdate *upd = g_new0(RgBatchUpdate, 1);
        upd->ctx = rg_ctx_ref(ctx);
        upd->gen = args->gen;
        upd->items = batch;
        upd->is_first_batch = first_batch;
        upd->is_final = TRUE;
        upd->total_so_far = total_count;
        g_idle_add(apply_rg_results_idle, upd);
    } else {
        g_ptr_array_free(batch, TRUE);
    }

    g_object_unref(args->cancel);
    rg_ctx_unref(ctx);
    g_free(args->query);
    g_free(args->root_dir);
    g_free(args);
    return NULL;
}

static void rg_cancel_active(RgSearchCtx *ctx) {
    pthread_mutex_lock(&ctx->lock);
    if (ctx->cancellable) {
        g_cancellable_cancel(ctx->cancellable);
        g_object_unref(ctx->cancellable);
        ctx->cancellable = NULL;
    }
    if (ctx->rg_pid > 0) {
        kill(ctx->rg_pid, SIGTERM);
        ctx->rg_pid = 0;
    }
    pthread_mutex_unlock(&ctx->lock);
}

static void rg_trigger_search(RgSearchCtx *ctx) {
    if (!ctx || ctx->closed) return;
    rg_cancel_active(ctx);

    ctx->search_gen++;
    const char *q = gtk_entry_get_text(GTK_ENTRY(ctx->entry));
    if (!q || *q == '\0') {
        gtk_list_store_clear(ctx->store);
        gtk_label_set_text(GTK_LABEL(ctx->status_lbl), "Type to search file contents with ripgrep...");
        return;
    }

    gtk_label_set_text(GTK_LABEL(ctx->status_lbl), "Searching...");

    pthread_mutex_lock(&ctx->lock);
    ctx->cancellable = g_cancellable_new();
    GCancellable *cancel = g_object_ref(ctx->cancellable);
    pthread_mutex_unlock(&ctx->lock);

    RgWorkerArgs *args = g_new0(RgWorkerArgs, 1);
    args->ctx = rg_ctx_ref(ctx);
    args->gen = ctx->search_gen;
    args->query = g_strdup(q);
    args->root_dir = g_strdup(ctx->root_dir);
    args->case_sensitive = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ctx->case_chk));
    args->is_regex = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ctx->regex_chk));
    args->include_hidden = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ctx->hidden_chk));
    args->cancel = cancel;

    GThread *t = g_thread_new("rg-search", rg_worker_thread, args);
    if (t) g_thread_unref(t);
}

static gboolean rg_debounce_cb(gpointer data) {
    RgSearchCtx *ctx = data;
    ctx->debounce_id = 0;
    rg_trigger_search(ctx);
    return G_SOURCE_REMOVE;
}

static void on_rg_entry_changed(GtkEditable *editable, gpointer data) {
    (void)editable;
    RgSearchCtx *ctx = data;
    if (ctx->debounce_id > 0) {
        g_source_remove(ctx->debounce_id);
        ctx->debounce_id = 0;
    }
    ctx->debounce_id = g_timeout_add(150, rg_debounce_cb, ctx);
}

static void on_rg_option_toggled(GtkToggleButton *btn, gpointer data) {
    (void)btn;
    rg_trigger_search((RgSearchCtx *)data);
}

static void rg_activate_selected(RgSearchCtx *ctx, gboolean reveal_in_folder) {
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(ctx->tree_view));
    GtkTreeModel *model = NULL;
    GtkTreeIter iter;
    if (!gtk_tree_selection_get_selected(sel, &model, &iter)) return;

    char *full_path = NULL;
    gtk_tree_model_get(model, &iter, RG_COL_FULL_PATH, &full_path, -1);
    if (full_path) {
        char *target = g_strdup(full_path);
        g_free(full_path);
        gtk_dialog_response(GTK_DIALOG(ctx->dialog), GTK_RESPONSE_CLOSE);

        if (reveal_in_folder) {
            char *parent = g_path_get_dirname(target);
            navigate_and_select(parent, target);
            g_free(parent);
        } else {
            open_file_or_binary(target);
        }
        g_free(target);
    }
}

static void on_rg_row_activated(GtkTreeView *tv, GtkTreePath *path, GtkTreeViewColumn *col, gpointer data) {
    (void)tv; (void)path; (void)col;
    rg_activate_selected((RgSearchCtx *)data, FALSE);
}

static gboolean on_rg_key_press(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    RgSearchCtx *ctx = data;

    if (ev->keyval == GDK_KEY_Escape) {
        gtk_dialog_response(GTK_DIALOG(ctx->dialog), GTK_RESPONSE_CLOSE);
        return TRUE;
    }

    if (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) {
        gboolean ctrl = (ev->state & GDK_CONTROL_MASK) != 0;
        if (gtk_tree_model_iter_n_children(GTK_TREE_MODEL(ctx->store), NULL) > 0) {
            rg_activate_selected(ctx, ctrl);
        } else {
            if (ctx->debounce_id > 0) {
                g_source_remove(ctx->debounce_id);
                ctx->debounce_id = 0;
            }
            rg_trigger_search(ctx);
        }
        return TRUE;
    }

    guint arrow = translate_ctrl_hjkl_to_arrow(ev);
    if (arrow == GDK_KEY_Left || arrow == GDK_KEY_Right) {
        dispatch_arrow_to_widget(ctx->entry, arrow);
        return TRUE;
    }

    guint nav_key = (arrow == GDK_KEY_Up || arrow == GDK_KEY_Down) ? arrow : ev->keyval;
    if (nav_key == GDK_KEY_Up || nav_key == GDK_KEY_Down) {
        GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(ctx->tree_view));
        GtkTreeModel *model = GTK_TREE_MODEL(ctx->store);
        GtkTreeIter iter;
        if (gtk_tree_selection_get_selected(sel, NULL, &iter)) {
            GtkTreePath *path = gtk_tree_model_get_path(model, &iter);
            if (nav_key == GDK_KEY_Down) gtk_tree_path_next(path);
            else gtk_tree_path_prev(path);
            if (gtk_tree_model_get_iter(model, &iter, path)) {
                gtk_tree_selection_select_path(sel, path);
                gtk_tree_view_set_cursor(GTK_TREE_VIEW(ctx->tree_view), path, NULL, FALSE);
                gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(ctx->tree_view), path, NULL, FALSE, 0, 0);
            }
            gtk_tree_path_free(path);
        }
        return TRUE;
    }

    return FALSE;
}

static void open_ripgrep_search_dialog(void) {
    char *search_root = is_in_trash() ? get_local_trash_files_dir() : g_strdup(app.current_dir);
    if (!search_root || !g_file_test(search_root, G_FILE_TEST_IS_DIR)) {
        g_free(search_root);
        set_status("Cannot search in this location");
        return;
    }

    RgSearchCtx *ctx = g_new0(RgSearchCtx, 1);
    ctx->ref_count = 1;
    ctx->root_dir = search_root;
    pthread_mutex_init(&ctx->lock, NULL);

    char *title = g_strdup_printf("Content Search (ripgrep) — %s", is_in_trash() ? "Trash" : search_root);
    ctx->dialog = gtk_dialog_new();
    gtk_window_set_transient_for(GTK_WINDOW(ctx->dialog), GTK_WINDOW(app.window));
    gtk_window_set_modal(GTK_WINDOW(ctx->dialog), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(ctx->dialog), TRUE);
    gtk_window_set_title(GTK_WINDOW(ctx->dialog), title);
    gtk_window_set_default_size(GTK_WINDOW(ctx->dialog), 840, 540);
    g_free(title);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(ctx->dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 10);
    gtk_box_set_spacing(GTK_BOX(content), 8);

    GtkWidget *top_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    ctx->entry = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(ctx->entry), "Search file contents with ripgrep (rg)...");
    ctx->case_chk = gtk_check_button_new_with_label("Case");
    ctx->regex_chk = gtk_check_button_new_with_label("Regex");
    ctx->hidden_chk = gtk_check_button_new_with_label("Hidden");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ctx->hidden_chk), app.show_hidden);

    gtk_box_pack_start(GTK_BOX(top_box), ctx->entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(top_box), ctx->case_chk, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(top_box), ctx->regex_chk, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(top_box), ctx->hidden_chk, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), top_box, FALSE, FALSE, 0);

    ctx->store = gtk_list_store_new(RG_NUM_COLS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    ctx->tree_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(ctx->store));
    gtk_tree_view_set_enable_search(GTK_TREE_VIEW(ctx->tree_view), FALSE);

    GtkCellRenderer *r_file = gtk_cell_renderer_text_new();
    g_object_set(r_file, "ellipsize", PANGO_ELLIPSIZE_START, NULL);
    GtkTreeViewColumn *col_file = gtk_tree_view_column_new_with_attributes("File", r_file, "text", RG_COL_FILE, NULL);
    gtk_tree_view_column_set_min_width(col_file, 200);
    gtk_tree_view_column_set_resizable(col_file, TRUE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(ctx->tree_view), col_file);

    GtkCellRenderer *r_line = gtk_cell_renderer_text_new();
    gtk_cell_renderer_set_alignment(r_line, 1.0, 0.5);
    GtkTreeViewColumn *col_line = gtk_tree_view_column_new_with_attributes("Line", r_line, "text", RG_COL_LINE, NULL);
    gtk_tree_view_column_set_min_width(col_line, 60);
    gtk_tree_view_append_column(GTK_TREE_VIEW(ctx->tree_view), col_line);

    GtkCellRenderer *r_match = gtk_cell_renderer_text_new();
    g_object_set(r_match, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
    GtkTreeViewColumn *col_match = gtk_tree_view_column_new_with_attributes("Match", r_match, "markup", RG_COL_MATCH_MARKUP, NULL);
    gtk_tree_view_column_set_expand(col_match, TRUE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(ctx->tree_view), col_match);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), ctx->tree_view);
    gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 0);

    GtkWidget *bot_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    ctx->status_lbl = gtk_label_new("Type to search file contents with ripgrep...");
    gtk_widget_set_halign(ctx->status_lbl, GTK_ALIGN_START);
    GtkWidget *hint_lbl = gtk_label_new("Enter: Open file  |  Ctrl+Enter: Reveal in folder  |  Esc: Close");
    gtk_widget_set_halign(hint_lbl, GTK_ALIGN_END);
    gtk_box_pack_start(GTK_BOX(bot_box), ctx->status_lbl, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(bot_box), hint_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), bot_box, FALSE, FALSE, 0);

    g_signal_connect(ctx->entry, "changed", G_CALLBACK(on_rg_entry_changed), ctx);
    g_signal_connect(ctx->case_chk, "toggled", G_CALLBACK(on_rg_option_toggled), ctx);
    g_signal_connect(ctx->regex_chk, "toggled", G_CALLBACK(on_rg_option_toggled), ctx);
    g_signal_connect(ctx->hidden_chk, "toggled", G_CALLBACK(on_rg_option_toggled), ctx);
    g_signal_connect(ctx->tree_view, "row-activated", G_CALLBACK(on_rg_row_activated), ctx);
    g_signal_connect(ctx->dialog, "key-press-event", G_CALLBACK(on_rg_key_press), ctx);

    gtk_widget_show_all(ctx->dialog);
    gtk_widget_grab_focus(ctx->entry);
    gtk_dialog_run(GTK_DIALOG(ctx->dialog));

    ctx->closed = TRUE;
    if (ctx->debounce_id > 0) {
        g_source_remove(ctx->debounce_id);
        ctx->debounce_id = 0;
    }
    rg_cancel_active(ctx);
    gtk_widget_destroy(ctx->dialog);
    rg_ctx_unref(ctx);
}


/* ==========================================================================
 * Disk Usage Analyzer (dua) — da-style multi-threaded BFS + cache engine
 * ========================================================================== */

#define DA_MAX_WORKERS   8
#define DA_WORKER_STACK  (256u * 1024u)
#define DA_CACHE_IO_BUF  (64u * 1024u)

typedef struct DaNode {
    uint64_t       size;
    uint64_t       items;
    int64_t        mtime_sec;
    const char    *name;
    struct DaNode *parent;
    struct DaNode *first_child;
    struct DaNode *next_sibling;
} DaNode;

typedef struct {
    dev_t dev;
    ino_t ino;
} DaInoKey;

typedef struct {
    DaInoKey *keys;
    size_t    cap;
    size_t    len;
} DaInoSet;

typedef struct {
    dev_t    dev;
    ino_t    ino;
    uint64_t sz;
} DaPendingHardlink;

struct DaScanCtx;

typedef struct {
    struct DaScanCtx  *ctx;
    FmArena           *arena;
    DaNode           **local_dirs;
    size_t             local_dirs_cap;
    DaPendingHardlink *local_hl;
    size_t             local_hl_cap;
} DaScanWorkerArg;

typedef struct DaScanCtx {
    DaNode          **q;
    size_t            head;
    size_t            tail;
    size_t            cap;
    int               active;
    bool              done;
    bool              abort;
    uint64_t          version;
    uint64_t          scanned_entries;
    dev_t             root_dev;
    DaInoSet          seen_inodes;
    pthread_mutex_t   mu;
    pthread_cond_t    cv;
    pthread_t        *threads;
    DaScanWorkerArg  *args;
    int               nthreads;
} DaScanCtx;

typedef struct {
    const char   *name;
    const DaNode *node;
    uint64_t      size;
    uint64_t      items;
    bool          is_dir;
} DaViewItem;

typedef struct {
    uint64_t size;
    uint64_t items;
    int64_t  mtime_sec;
    uint32_t name_len;
    uint32_t nchild;
} DaCacheNodeHdr;

enum {
    DUA_COL_ICON,
    DUA_COL_NAME,
    DUA_COL_SIZE_STR,
    DUA_COL_PCT,
    DUA_COL_PCT_STR,
    DUA_COL_ITEMS,
    DUA_COL_FULL_PATH,
    DUA_COL_IS_DIR,
    DUA_COL_NODE_PTR,
    DUA_COL_SIZE_VAL,
    DUA_NUM_COLS
};

typedef struct {
    GtkWidget    *dialog;
    GtkWidget    *path_lbl;
    GtkWidget    *up_btn;
    GtkWidget    *tree_view;
    GtkListStore *store;
    GtkWidget    *status_lbl;

    char          root_path[PATH_MAX];
    FmArena       arena;
    FmArena       worker_arenas[DA_MAX_WORKERS];
    FmArena       file_arena;
    DaNode       *root_node;
    DaNode       *cur_node;
    DaScanCtx    *scan;
    uint64_t      last_scan_ver;
    DaViewItem   *view;
    size_t        view_len;
    size_t        view_cap;
    DaViewItem   *cur_files;
    size_t        cur_files_len;
    size_t        cur_files_cap;
    const DaNode *cur_files_owner;
    uint64_t      cur_size;
    uint64_t      cur_items;
    bool          need_cache_save;
    bool          from_cache;
    gboolean      closed;
    guint         timer_id;
} DuaCtx;

static size_t da_build_node_path(const DaNode *n, char *out, size_t out_sz) {
    if (out_sz == 0) return 0;
    const DaNode *stack[256];
    int depth = 0;
    const DaNode *cur = n;
    while (cur && depth < 256) {
        stack[depth++] = cur;
        cur = cur->parent;
    }
    if (depth == 0) {
        out[0] = '\0';
        return 0;
    }
    const char *base = stack[depth - 1]->name;
    size_t pos = strlen(base);
    if (pos >= out_sz) pos = out_sz - 1;
    memcpy(out, base, pos);
    for (int i = depth - 2; i >= 0; i--) {
        const char *seg = stack[i]->name;
        size_t slen = strlen(seg);
        if (!(pos == 1 && out[0] == '/')) {
            if (pos < out_sz - 1) out[pos++] = '/';
        }
        size_t rem = out_sz - 1 - pos;
        size_t copy = slen < rem ? slen : rem;
        memcpy(out + pos, seg, copy);
        pos += copy;
    }
    out[pos] = '\0';
    return pos;
}

static inline uint64_t da_hash_ino(dev_t d, ino_t i) {
    uint64_t h = ((uint64_t)d * 11400714819323198485ULL) ^ ((uint64_t)i * 14029467366897019727ULL);
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    return h;
}

static void da_inoset_grow(DaInoSet *s) {
    size_t new_cap = s->cap ? s->cap * 2 : 1024;
    DaInoKey *nk = g_malloc0(new_cap * sizeof(DaInoKey));
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < s->cap; i++) {
        if (s->keys[i].ino != 0 || s->keys[i].dev != 0) {
            size_t idx = (size_t)(da_hash_ino(s->keys[i].dev, s->keys[i].ino) & mask);
            while (nk[idx].ino != 0 || nk[idx].dev != 0) idx = (idx + 1) & mask;
            nk[idx] = s->keys[i];
        }
    }
    g_free(s->keys);
    s->keys = nk;
    s->cap = new_cap;
}

static bool da_inoset_insert(DaInoSet *s, dev_t d, ino_t ino) {
    if (d == 0 && ino == 0) return true;
    if ((s->len + 1) * 2 >= s->cap) da_inoset_grow(s);
    size_t mask = s->cap - 1;
    size_t idx = (size_t)(da_hash_ino(d, ino) & mask);
    while (s->keys[idx].ino != 0 || s->keys[idx].dev != 0) {
        if (s->keys[idx].dev == d && s->keys[idx].ino == ino) return false;
        idx = (idx + 1) & mask;
    }
    s->keys[idx].dev = d;
    s->keys[idx].ino = ino;
    s->len++;
    return true;
}

static void da_inoset_free(DaInoSet *s) {
    g_free(s->keys);
    s->keys = NULL;
    s->cap = 0;
    s->len = 0;
}

static inline bool da_is_virtual_fs_path(const char *path, size_t len) {
    if (path[0] != '/' || len > 5 || len < 4) return false;
    if (len == 5) return memcmp(path, "/proc", 5) == 0;
    return memcmp(path, "/sys", 4) == 0 ||
           memcmp(path, "/dev", 4) == 0 ||
           memcmp(path, "/run", 4) == 0;
}

static void da_propagate_locked(DaNode *dir, uint64_t add_bytes, uint64_t add_items) {
    for (DaNode *p = dir; p; p = p->parent) {
        p->size += add_bytes;
        p->items += add_items;
    }
}

static void *da_scan_worker(void *arg) {
    DaScanWorkerArg *wa = (DaScanWorkerArg *)arg;
    DaScanCtx *ctx = wa->ctx;
    FmArena *wa_arena = wa->arena;

    for (;;) {
        pthread_mutex_lock(&ctx->mu);
        while (!ctx->done && !ctx->abort && ctx->head == ctx->tail) {
            if (ctx->active == 0) {
                ctx->done = true;
                pthread_cond_broadcast(&ctx->cv);
                pthread_mutex_unlock(&ctx->mu);
                return NULL;
            }
            pthread_cond_wait(&ctx->cv, &ctx->mu);
        }
        if (ctx->done || ctx->abort) {
            pthread_mutex_unlock(&ctx->mu);
            return NULL;
        }
        DaNode *dir = ctx->q[ctx->head++];
        if (ctx->head == ctx->tail) {
            ctx->head = 0;
            ctx->tail = 0;
        }
        ctx->active++;
        char dir_path[PATH_MAX];
        size_t dir_len = da_build_node_path(dir, dir_path, sizeof(dir_path));
        pthread_mutex_unlock(&ctx->mu);

        if (da_is_virtual_fs_path(dir_path, dir_len)) {
            pthread_mutex_lock(&ctx->mu);
            ctx->active--;
            if (ctx->head == ctx->tail && ctx->active == 0) {
                ctx->done = true;
                pthread_cond_broadcast(&ctx->cv);
            }
            pthread_mutex_unlock(&ctx->mu);
            continue;
        }

        DIR *dp = opendir(dir_path);
        if (dp) {
            int dfd = dirfd(dp);
            uint64_t add_bytes = 0;
            uint64_t add_items = 0;
            size_t local_dir_len = 0;
            size_t local_hl_len = 0;
            struct dirent *de;

            while ((de = readdir(dp)) != NULL) {
                const char *dname = de->d_name;
                if (fm_is_dot_entry(dname)) continue;

                struct stat st;
                if (fstatat(dfd, dname, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;

                if (S_ISDIR(st.st_mode)) {
                    size_t nlen = strlen(dname);
                    DaNode *child = fm_arena_alloc(wa_arena, sizeof(DaNode), _Alignof(DaNode));
                    child->size = 0;
                    child->items = 0;
                    child->mtime_sec = (int64_t)st.st_mtime;
                    child->name = fm_arena_strdup_n(wa_arena, dname, nlen);
                    child->parent = dir;
                    child->first_child = NULL;
                    child->next_sibling = NULL;

                    if (local_dir_len == wa->local_dirs_cap) {
                        wa->local_dirs_cap = wa->local_dirs_cap ? wa->local_dirs_cap * 2 : 32;
                        wa->local_dirs = g_realloc(wa->local_dirs, wa->local_dirs_cap * sizeof(DaNode *));
                    }
                    wa->local_dirs[local_dir_len++] = child;
                    add_items++;
                } else {
                    uint64_t sz = (uint64_t)st.st_blocks * 512u;
                    if (sz == 0 && st.st_size > 0 && S_ISLNK(st.st_mode))
                        sz = (uint64_t)st.st_size;
                    if (st.st_nlink > 1) {
                        if (local_hl_len == wa->local_hl_cap) {
                            wa->local_hl_cap = wa->local_hl_cap ? wa->local_hl_cap * 2 : 32;
                            wa->local_hl = g_realloc(wa->local_hl, wa->local_hl_cap * sizeof(DaPendingHardlink));
                        }
                        wa->local_hl[local_hl_len].dev = st.st_dev;
                        wa->local_hl[local_hl_len].ino = st.st_ino;
                        wa->local_hl[local_hl_len].sz = sz;
                        local_hl_len++;
                    } else {
                        add_bytes += sz;
                        add_items++;
                    }
                }
            }
            closedir(dp);

            if (local_dir_len > 0 || local_hl_len > 0 || add_bytes > 0 || add_items > 0) {
                pthread_mutex_lock(&ctx->mu);
                if (!ctx->abort) {
                    for (size_t i = 0; i < local_hl_len; i++) {
                        if (da_inoset_insert(&ctx->seen_inodes, wa->local_hl[i].dev, wa->local_hl[i].ino)) {
                            add_bytes += wa->local_hl[i].sz;
                            add_items++;
                        }
                    }
                    if (local_dir_len > 0) {
                        for (size_t i = 0; i < local_dir_len; i++) {
                            DaNode *child = wa->local_dirs[i];
                            child->next_sibling = dir->first_child;
                            dir->first_child = child;
                        }
                        if (ctx->head == ctx->tail) {
                            ctx->head = 0;
                            ctx->tail = 0;
                        }
                        size_t need = ctx->tail + local_dir_len;
                        if (need > ctx->cap) {
                            size_t ncap = ctx->cap ? ctx->cap * 2 : 128;
                            while (ncap < need) ncap *= 2;
                            ctx->q = g_realloc(ctx->q, ncap * sizeof(DaNode *));
                            ctx->cap = ncap;
                        }
                        memcpy(ctx->q + ctx->tail, wa->local_dirs, local_dir_len * sizeof(DaNode *));
                        ctx->tail += local_dir_len;
                        if (local_dir_len == 1) {
                            pthread_cond_signal(&ctx->cv);
                        } else {
                            pthread_cond_broadcast(&ctx->cv);
                        }
                    }
                    if (add_bytes > 0 || add_items > 0) {
                        da_propagate_locked(dir, add_bytes, add_items);
                        ctx->scanned_entries += add_items;
                    }
                    ctx->version++;
                }
                pthread_mutex_unlock(&ctx->mu);
            }
        }

        pthread_mutex_lock(&ctx->mu);
        ctx->active--;
        if (ctx->head == ctx->tail && ctx->active == 0) {
            ctx->done = true;
            pthread_cond_broadcast(&ctx->cv);
        }
        pthread_mutex_unlock(&ctx->mu);
    }
}

static int da_detect_workers(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 2) return 2;
    if (n > DA_MAX_WORKERS) return DA_MAX_WORKERS;
    return (int)n;
}

static void da_stop_scan(DuaCtx *ctx) {
    if (!ctx->scan) return;
    DaScanCtx *sc = ctx->scan;
    pthread_mutex_lock(&sc->mu);
    sc->abort = true;
    pthread_cond_broadcast(&sc->cv);
    pthread_mutex_unlock(&sc->mu);

    for (int i = 0; i < sc->nthreads; i++) {
        if (sc->threads[i]) pthread_join(sc->threads[i], NULL);
        g_free(sc->args[i].local_dirs);
        g_free(sc->args[i].local_hl);
    }
    g_free(sc->args);
    g_free(sc->threads);
    g_free(sc->q);
    da_inoset_free(&sc->seen_inodes);
    pthread_cond_destroy(&sc->cv);
    pthread_mutex_destroy(&sc->mu);
    g_free(sc);
    ctx->scan = NULL;
}

static bool da_scan_is_done(DuaCtx *ctx, uint64_t *out_ver, uint64_t *out_entries) {
    if (!ctx->scan) {
        if (out_ver) *out_ver = ctx->last_scan_ver;
        if (out_entries) *out_entries = ctx->root_node ? ctx->root_node->items : 0;
        return true;
    }
    pthread_mutex_lock(&ctx->scan->mu);
    bool d = ctx->scan->done;
    if (out_ver) *out_ver = ctx->scan->version;
    if (out_entries) *out_entries = ctx->scan->scanned_entries;
    pthread_mutex_unlock(&ctx->scan->mu);
    return d;
}

static void da_reset_all_arenas(DuaCtx *ctx) {
    fm_arena_reset(&ctx->arena);
    for (int i = 0; i < DA_MAX_WORKERS; i++) {
        fm_arena_reset(&ctx->worker_arenas[i]);
    }
}

static void da_free_all_arenas(DuaCtx *ctx) {
    fm_arena_free(&ctx->arena);
    for (int i = 0; i < DA_MAX_WORKERS; i++) {
        fm_arena_free(&ctx->worker_arenas[i]);
    }
}

static void da_start_scan(DuaCtx *ctx) {
    da_stop_scan(ctx);
    ctx->root_node = NULL;
    ctx->cur_node = NULL;
    ctx->cur_files_owner = NULL;
    ctx->last_scan_ver = 0;
    ctx->from_cache = false;
    da_reset_all_arenas(ctx);

    struct stat rst;
    if (stat(ctx->root_path, &rst) != 0) return;

    DaNode *root = fm_arena_alloc(&ctx->arena, sizeof(DaNode), _Alignof(DaNode));
    root->size = 0;
    root->items = 0;
    root->mtime_sec = (int64_t)rst.st_mtime;
    root->name = fm_arena_strdup(&ctx->arena, ctx->root_path);
    root->parent = NULL;
    root->first_child = NULL;
    root->next_sibling = NULL;

    DaScanCtx *sc = g_malloc0(sizeof(DaScanCtx));
    sc->root_dev = rst.st_dev;
    pthread_mutex_init(&sc->mu, NULL);
    pthread_cond_init(&sc->cv, NULL);
    sc->cap = 128;
    sc->q = g_malloc(sc->cap * sizeof(DaNode *));
    sc->q[sc->tail++] = root;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, DA_WORKER_STACK);

    int nw = da_detect_workers();
    sc->threads = g_malloc((size_t)nw * sizeof(pthread_t));
    sc->args = g_malloc0((size_t)nw * sizeof(DaScanWorkerArg));
    sc->nthreads = nw;
    for (int i = 0; i < nw; i++) {
        sc->args[i].ctx = sc;
        sc->args[i].arena = &ctx->worker_arenas[i];
        if (pthread_create(&sc->threads[i], &attr, da_scan_worker, &sc->args[i]) != 0) {
            da_scan_worker(&sc->args[i]);
            sc->threads[i] = (pthread_t)0;
        }
    }
    pthread_attr_destroy(&attr);

    ctx->root_node = root;
    ctx->cur_node = root;
    ctx->scan = sc;
}

static void da_refresh_cur_files(DuaCtx *ctx) {
    if (!ctx->cur_node) {
        ctx->cur_files_len = 0;
        ctx->cur_files_owner = NULL;
        return;
    }
    if (ctx->cur_files_owner == ctx->cur_node) return;

    ctx->cur_files_len = 0;
    fm_arena_reset(&ctx->file_arena);
    ctx->cur_files_owner = ctx->cur_node;

    char dir_path[PATH_MAX];
    da_build_node_path(ctx->cur_node, dir_path, sizeof(dir_path));

    DIR *dp = opendir(dir_path);
    if (!dp) return;
    int dfd = dirfd(dp);

    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        const char *dname = de->d_name;
        if (fm_is_dot_entry(dname)) continue;
#ifdef DT_DIR
        if (de->d_type == DT_DIR) continue;
#endif
        struct stat st;
        if (fstatat(dfd, dname, &st, AT_SYMLINK_NOFOLLOW) != 0 || S_ISDIR(st.st_mode))
            continue;

        if (ctx->cur_files_len == ctx->cur_files_cap) {
            ctx->cur_files_cap = ctx->cur_files_cap ? ctx->cur_files_cap * 2 : 32;
            ctx->cur_files = g_realloc(ctx->cur_files, ctx->cur_files_cap * sizeof(DaViewItem));
        }
        uint64_t sz = (uint64_t)st.st_blocks * 512u;
        if (sz == 0 && st.st_size > 0 && S_ISLNK(st.st_mode))
            sz = (uint64_t)st.st_size;

        DaViewItem *vi = &ctx->cur_files[ctx->cur_files_len++];
        vi->name = fm_arena_strdup(&ctx->file_arena, dname);
        vi->node = NULL;
        vi->size = sz;
        vi->items = 1;
        vi->is_dir = false;
    }
    closedir(dp);
}

static int da_cmp_view_desc(const void *a, const void *b) {
    const DaViewItem *va = (const DaViewItem *)a;
    const DaViewItem *vb = (const DaViewItem *)b;
    if (va->size != vb->size) return (vb->size > va->size) ? 1 : -1;
    return strcasecmp(va->name, vb->name);
}

static uint64_t da_fnv1a_path(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint64_t)*p;
        h *= 1099511628211ULL;
    }
    return h;
}

static bool da_get_cache_path(const char *root_path, char *out, size_t out_sz, bool ensure_dir) {
    const char *home = getenv("HOME");
    if (!home || !*home) return false;

    char d1[PATH_MAX], d2[PATH_MAX];
    fm_join_path(d1, sizeof(d1), home, ".cache");
    fm_join_path(d2, sizeof(d2), d1, "da");
    if (ensure_dir) {
        mkdir(d1, 0755);
        mkdir(d2, 0755);
    }
    uint64_t h = da_fnv1a_path(root_path);
    char fname[32];
    snprintf(fname, sizeof(fname), "%016llx.cache", (unsigned long long)h);
    fm_join_path(out, out_sz, d2, fname);
    return true;
}

static void da_save_node_rec(FILE *fp, const DaNode *n) {
    DaCacheNodeHdr hdr;
    hdr.size = n->size;
    hdr.items = n->items;
    hdr.mtime_sec = n->mtime_sec;
    hdr.name_len = (uint32_t)strlen(n->name);
    uint32_t nchild = 0;
    for (DaNode *c = n->first_child; c; c = c->next_sibling) nchild++;
    hdr.nchild = nchild;
    fwrite(&hdr, sizeof(hdr), 1, fp);
    fwrite(n->name, 1, hdr.name_len, fp);
    for (DaNode *c = n->first_child; c; c = c->next_sibling) {
        da_save_node_rec(fp, c);
    }
}

static void da_save_cache(const DuaCtx *ctx) {
    if (!ctx->root_node) return;
    char cpath[PATH_MAX];
    if (!da_get_cache_path(ctx->root_path, cpath, sizeof(cpath), true)) return;
    FILE *fp = fopen(cpath, "wb");
    if (!fp) return;
    char *iobuf = g_malloc(DA_CACHE_IO_BUF);
    setvbuf(fp, iobuf, _IOFBF, DA_CACHE_IO_BUF);
    static const char magic[4] = {'D', 'A', 'C', '3'};
    uint32_t rlen = (uint32_t)strlen(ctx->root_path);
    fwrite(magic, 1, 4, fp);
    fwrite(&rlen, sizeof(uint32_t), 1, fp);
    fwrite(ctx->root_path, 1, rlen, fp);
    da_save_node_rec(fp, ctx->root_node);
    fclose(fp);
    g_free(iobuf);
}

static DaNode *da_load_node_rec(FILE *fp, FmArena *a, DaNode *parent) {
    DaCacheNodeHdr hdr;
    if (fread(&hdr, sizeof(hdr), 1, fp) != 1) return NULL;
    if (hdr.name_len >= PATH_MAX) return NULL;

    char *name = fm_arena_alloc(a, (size_t)hdr.name_len + 1, 1);
    if (hdr.name_len > 0 && fread(name, 1, hdr.name_len, fp) != hdr.name_len) return NULL;
    name[hdr.name_len] = '\0';

    DaNode *n = fm_arena_alloc(a, sizeof(DaNode), _Alignof(DaNode));
    n->size = hdr.size;
    n->items = hdr.items;
    n->mtime_sec = hdr.mtime_sec;
    n->name = name;
    n->parent = parent;
    n->first_child = NULL;
    n->next_sibling = NULL;

    for (uint32_t i = 0; i < hdr.nchild; i++) {
        DaNode *child = da_load_node_rec(fp, a, n);
        if (!child) return NULL;
        child->next_sibling = n->first_child;
        n->first_child = child;
    }
    return n;
}

static bool da_load_cache(DuaCtx *ctx) {
    char cpath[PATH_MAX];
    if (!da_get_cache_path(ctx->root_path, cpath, sizeof(cpath), false)) return false;
    FILE *fp = fopen(cpath, "rb");
    if (!fp) return false;
    char *iobuf = g_malloc(DA_CACHE_IO_BUF);
    setvbuf(fp, iobuf, _IOFBF, DA_CACHE_IO_BUF);

    char magic[4];
    uint32_t rlen = 0;
    if (fread(magic, 1, 4, fp) != 4 || memcmp(magic, "DAC3", 4) != 0 ||
        fread(&rlen, sizeof(uint32_t), 1, fp) != 1 || rlen >= PATH_MAX) {
        fclose(fp);
        g_free(iobuf);
        return false;
    }
    char rbuf[PATH_MAX];
    if (fread(rbuf, 1, rlen, fp) != rlen) {
        fclose(fp);
        g_free(iobuf);
        return false;
    }
    rbuf[rlen] = '\0';
    if (strcmp(rbuf, ctx->root_path) != 0) {
        fclose(fp);
        g_free(iobuf);
        return false;
    }

    da_stop_scan(ctx);
    da_reset_all_arenas(ctx);
    DaNode *root = da_load_node_rec(fp, &ctx->arena, NULL);
    fclose(fp);
    g_free(iobuf);
    if (!root) {
        da_reset_all_arenas(ctx);
        return false;
    }

    ctx->root_node = root;
    ctx->cur_node = root;
    ctx->cur_files_owner = NULL;
    ctx->from_cache = true;
    return true;
}

static bool da_cache_dir_fresh(const DaNode *n, char *path, size_t path_len) {
    if (da_is_virtual_fs_path(path, path_len)) return true;
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    if ((int64_t)st.st_mtime != n->mtime_sec) return false;

    for (DaNode *c = n->first_child; c; c = c->next_sibling) {
        size_t nlen = strlen(c->name);
        size_t saved = path_len;
        if (path_len == 1 && path[0] == '/') {
            if (1 + nlen >= PATH_MAX) return false;
            memcpy(path + 1, c->name, nlen);
            path[1 + nlen] = '\0';
            if (!da_cache_dir_fresh(c, path, 1 + nlen)) return false;
        } else {
            if (path_len + 1 + nlen >= PATH_MAX) return false;
            path[path_len] = '/';
            memcpy(path + path_len + 1, c->name, nlen);
            path[path_len + 1 + nlen] = '\0';
            if (!da_cache_dir_fresh(c, path, path_len + 1 + nlen)) return false;
        }
        path[saved] = '\0';
    }
    return true;
}

static bool da_cache_is_fresh(const DaNode *root) {
    if (!root) return false;
    char path[PATH_MAX];
    size_t len = strlen(root->name);
    if (len >= sizeof(path)) return false;
    memcpy(path, root->name, len + 1);
    return da_cache_dir_fresh(root, path, len);
}

static void dua_refresh_view(DuaCtx *ctx, const DaNode *select_node) {
    if (!ctx || ctx->closed || !ctx->cur_node || !ctx->store) return;

    ctx->view_len = 0;
    ctx->cur_size = 0;
    ctx->cur_items = 0;

    da_refresh_cur_files(ctx);

    uint64_t scanned_entries = 0;
    bool done = true;
    if (ctx->scan) {
        pthread_mutex_lock(&ctx->scan->mu);
        done = ctx->scan->done;
        scanned_entries = ctx->scan->scanned_entries;
    } else {
        scanned_entries = ctx->root_node ? ctx->root_node->items : 0;
    }

    ctx->cur_size = ctx->cur_node->size;
    ctx->cur_items = ctx->cur_node->items;
    size_t nchild = 0;
    for (DaNode *c = ctx->cur_node->first_child; c; c = c->next_sibling) nchild++;
    size_t total = nchild + ctx->cur_files_len;
    if (total > ctx->view_cap) {
        ctx->view_cap = total < 64 ? 64 : total;
        ctx->view = g_realloc(ctx->view, ctx->view_cap * sizeof(DaViewItem));
    }
    for (DaNode *c = ctx->cur_node->first_child; c; c = c->next_sibling) {
        DaViewItem *vi = &ctx->view[ctx->view_len++];
        vi->name = c->name;
        vi->node = c;
        vi->size = c->size;
        vi->items = c->items;
        vi->is_dir = true;
    }
    if (ctx->scan) {
        pthread_mutex_unlock(&ctx->scan->mu);
    }

    if (ctx->cur_files_len > 0) {
        memcpy(ctx->view + ctx->view_len, ctx->cur_files, ctx->cur_files_len * sizeof(DaViewItem));
        ctx->view_len += ctx->cur_files_len;
    }

    if (ctx->view_len > 1) {
        qsort(ctx->view, ctx->view_len, sizeof(DaViewItem), da_cmp_view_desc);
    }

    char cur_path[PATH_MAX];
    da_build_node_path(ctx->cur_node, cur_path, sizeof(cur_path));

    char *total_sz_str = format_size((goffset)ctx->cur_size, FALSE);
    char *header_txt = g_strdup_printf("%s  —  %s (%llu items)",
                                       cur_path, total_sz_str, (unsigned long long)ctx->cur_items);
    gtk_label_set_text(GTK_LABEL(ctx->path_lbl), header_txt);
    gtk_widget_set_sensitive(ctx->up_btn, ctx->cur_node->parent != NULL);
    g_free(total_sz_str);
    g_free(header_txt);

    gtk_list_store_clear(ctx->store);
    int select_idx = 0;

    for (size_t i = 0; i < ctx->view_len; i++) {
        const DaViewItem *vi = &ctx->view[i];
        if (select_node && vi->node == select_node) {
            select_idx = (int)i;
        }
        char full_path[PATH_MAX];
        fm_join_path(full_path, sizeof(full_path), cur_path, vi->name);

        GdkPixbuf *pix = get_cached_icon_by_ext(vi->is_dir, vi->name, 18);
        char *sz_str = format_size((goffset)vi->size, FALSE);
        int pct = (ctx->cur_size > 0) ? (int)((vi->size * 100.0) / ctx->cur_size + 0.5) : 0;
        if (pct > 100) pct = 100;
        char pct_str[16];
        snprintf(pct_str, sizeof(pct_str), "%.1f%%",
                 (ctx->cur_size > 0) ? (vi->size * 100.0) / ctx->cur_size : 0.0);

        char items_str[32];
        if (vi->is_dir) {
            snprintf(items_str, sizeof(items_str), "%llu", (unsigned long long)vi->items);
        } else {
            items_str[0] = '\0';
        }

        GtkTreeIter iter;
        gtk_list_store_append(ctx->store, &iter);
        gtk_list_store_set(ctx->store, &iter,
                           DUA_COL_ICON, pix,
                           DUA_COL_NAME, vi->name,
                           DUA_COL_SIZE_STR, sz_str,
                           DUA_COL_PCT, pct,
                           DUA_COL_PCT_STR, pct_str,
                           DUA_COL_ITEMS, items_str,
                           DUA_COL_FULL_PATH, full_path,
                           DUA_COL_IS_DIR, (gboolean)vi->is_dir,
                           DUA_COL_NODE_PTR, (gpointer)vi->node,
                           DUA_COL_SIZE_VAL, (guint64)vi->size,
                           -1);

        if (pix) g_object_unref(pix);
        g_free(sz_str);
    }

    if (ctx->view_len > 0) {
        GtkTreePath *p = gtk_tree_path_new_from_indices(select_idx, -1);
        GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(ctx->tree_view));
        gtk_tree_selection_select_path(sel, p);
        gtk_tree_view_set_cursor(GTK_TREE_VIEW(ctx->tree_view), p, NULL, FALSE);
        gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(ctx->tree_view), p, NULL, FALSE, 0, 0);
        gtk_tree_path_free(p);
    }

    char status_buf[160];
    if (!done) {
        snprintf(status_buf, sizeof(status_buf), "Scanning... (%llu items)",
                 (unsigned long long)scanned_entries);
    } else if (ctx->from_cache) {
        snprintf(status_buf, sizeof(status_buf), "Cached (%llu items) — r to rescan",
                 (unsigned long long)scanned_entries);
    } else {
        snprintf(status_buf, sizeof(status_buf), "Scan complete (%llu items)",
                 (unsigned long long)scanned_entries);
    }
    gtk_label_set_text(GTK_LABEL(ctx->status_lbl), status_buf);
}

static gboolean dua_timer_tick(gpointer data) {
    DuaCtx *ctx = data;
    if (!ctx || ctx->closed) return G_SOURCE_REMOVE;

    uint64_t ver = 0;
    uint64_t entries = 0;
    bool done = da_scan_is_done(ctx, &ver, &entries);

    if (!done) {
        if (ver != ctx->last_scan_ver) {
            ctx->last_scan_ver = ver;
            dua_refresh_view(ctx, NULL);
        }
        return G_SOURCE_CONTINUE;
    }

    ctx->last_scan_ver = ver;
    da_stop_scan(ctx);
    if (ctx->need_cache_save) {
        da_save_cache(ctx);
        ctx->need_cache_save = false;
    }
    dua_refresh_view(ctx, NULL);
    ctx->timer_id = 0;
    return G_SOURCE_REMOVE;
}

static void dua_rescan(DuaCtx *ctx) {
    if (ctx->timer_id > 0) {
        g_source_remove(ctx->timer_id);
        ctx->timer_id = 0;
    }
    da_start_scan(ctx);
    ctx->need_cache_save = true;
    dua_refresh_view(ctx, NULL);
    ctx->timer_id = g_timeout_add(120, dua_timer_tick, ctx);
}

static void dua_go_up(DuaCtx *ctx) {
    if (ctx->cur_node && ctx->cur_node->parent) {
        const DaNode *prev = ctx->cur_node;
        ctx->cur_node = ctx->cur_node->parent;
        ctx->cur_files_owner = NULL;
        dua_refresh_view(ctx, prev);
    }
}

static void on_dua_up_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    dua_go_up((DuaCtx *)data);
}

static void dua_activate_selected(DuaCtx *ctx, gboolean open_in_fm) {
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(ctx->tree_view));
    GtkTreeModel *model = NULL;
    GtkTreeIter iter;
    if (!gtk_tree_selection_get_selected(sel, &model, &iter)) return;

    char *full_path = NULL;
    gboolean is_dir = FALSE;
    gpointer node_ptr = NULL;
    gtk_tree_model_get(model, &iter,
                       DUA_COL_FULL_PATH, &full_path,
                       DUA_COL_IS_DIR, &is_dir,
                       DUA_COL_NODE_PTR, &node_ptr,
                       -1);
    if (!full_path) return;

    if (open_in_fm) {
        gtk_dialog_response(GTK_DIALOG(ctx->dialog), GTK_RESPONSE_CLOSE);
        if (is_dir) {
            navigate_to(full_path, TRUE);
        } else {
            char *parent = g_path_get_dirname(full_path);
            navigate_and_select(parent, full_path);
            g_free(parent);
        }
        g_free(full_path);
        return;
    }

    if (is_dir && node_ptr) {
        ctx->cur_node = (DaNode *)node_ptr;
        ctx->cur_files_owner = NULL;
        dua_refresh_view(ctx, NULL);
    } else {
        gtk_dialog_response(GTK_DIALOG(ctx->dialog), GTK_RESPONSE_CLOSE);
        open_file_or_binary(full_path);
    }
    g_free(full_path);
}

static void dua_trash_selected(DuaCtx *ctx) {
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(ctx->tree_view));
    GtkTreeModel *model = NULL;
    GtkTreeIter iter;
    if (!gtk_tree_selection_get_selected(sel, &model, &iter)) return;

    char *full_path = NULL;
    gboolean is_dir = FALSE;
    gpointer node_ptr = NULL;
    guint64 item_size = 0;
    gtk_tree_model_get(model, &iter,
                       DUA_COL_FULL_PATH, &full_path,
                       DUA_COL_IS_DIR, &is_dir,
                       DUA_COL_NODE_PTR, &node_ptr,
                       DUA_COL_SIZE_VAL, &item_size,
                       -1);
    if (!full_path) return;

    GFile *f = g_file_new_for_path(full_path);
    GError *err = NULL;
    gboolean ok = g_file_trash(f, NULL, &err);
    if (!ok) {
        if (err) g_error_free(err);
        err = NULL;
        ok = delete_recursive(f, &err);
        if (!ok) {
            set_status("Delete error: %s", err ? err->message : "unknown");
            if (err) g_error_free(err);
        }
    }
    g_object_unref(f);
    g_free(full_path);

    if (ok) {
        if (ctx->scan) pthread_mutex_lock(&ctx->scan->mu);
        uint64_t rem_size = item_size;
        uint64_t rem_items = 1;
        if (is_dir && node_ptr) {
            DaNode *node = (DaNode *)node_ptr;
            rem_size = node->size;
            rem_items = node->items + 1;
            DaNode *parent = node->parent;
            if (parent) {
                DaNode **pp = &parent->first_child;
                while (*pp) {
                    if (*pp == node) {
                        *pp = node->next_sibling;
                        break;
                    }
                    pp = &(*pp)->next_sibling;
                }
            }
        }
        for (DaNode *p = ctx->cur_node; p != NULL; p = p->parent) {
            p->size = (p->size >= rem_size) ? (p->size - rem_size) : 0;
            p->items = (p->items >= rem_items) ? (p->items - rem_items) : 0;
        }
        if (ctx->scan) pthread_mutex_unlock(&ctx->scan->mu);

        ctx->cur_files_owner = NULL;
        ctx->from_cache = false;
        if (!ctx->scan) {
            da_save_cache(ctx);
        } else {
            ctx->need_cache_save = true;
        }
        dua_refresh_view(ctx, NULL);
        load_bookmarks();
        refresh_dir();
    }
}

static void on_dua_row_activated(GtkTreeView *tv, GtkTreePath *path, GtkTreeViewColumn *col, gpointer data) {
    (void)tv; (void)path; (void)col;
    dua_activate_selected((DuaCtx *)data, FALSE);
}

static gboolean on_dua_key_press(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    DuaCtx *ctx = data;

    if (ev->keyval == GDK_KEY_Escape) {
        gtk_dialog_response(GTK_DIALOG(ctx->dialog), GTK_RESPONSE_CLOSE);
        return TRUE;
    }

    GdkModifierType mods = ev->state & gtk_accelerator_get_default_mod_mask();
    guint keyval = (ev->keyval >= 0xFF00) ? ev->keyval : gdk_keyval_to_lower(ev->keyval);

    if (mods == 0 && (keyval == GDK_KEY_r || keyval == GDK_KEY_Cyrillic_ka)) {
        dua_rescan(ctx);
        return TRUE;
    }

    if (app.binds[ACT_UP].id && app.binds[ACT_UP].keyval == keyval && app.binds[ACT_UP].mods == mods) {
        dua_go_up(ctx);
        return TRUE;
    }

    guint arrow = translate_ctrl_hjkl_to_arrow(ev);
    if (arrow != 0) {
        if (arrow == GDK_KEY_Left) {
            dua_go_up(ctx);
            return TRUE;
        }
        if (arrow == GDK_KEY_Right) {
            dua_activate_selected(ctx, FALSE);
            return TRUE;
        }
        dispatch_arrow_to_widget(ctx->tree_view, arrow);
        return TRUE;
    }

    if (ev->keyval == GDK_KEY_BackSpace || ev->keyval == GDK_KEY_Left) {
        dua_go_up(ctx);
        return TRUE;
    }
    if (ev->keyval == GDK_KEY_Right) {
        dua_activate_selected(ctx, FALSE);
        return TRUE;
    }
    if (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) {
        gboolean ctrl = (ev->state & GDK_CONTROL_MASK) != 0;
        dua_activate_selected(ctx, ctrl);
        return TRUE;
    }
    if (ev->keyval == GDK_KEY_Delete) {
        dua_trash_selected(ctx);
        return TRUE;
    }
    return FALSE;
}

static void open_disk_usage_dialog(void) {
    char *root_dir = is_in_trash() ? get_local_trash_files_dir() : g_strdup(app.current_dir);
    if (!root_dir || !g_file_test(root_dir, G_FILE_TEST_IS_DIR)) {
        g_free(root_dir);
        set_status("Cannot analyze disk usage here");
        return;
    }

    DuaCtx *ctx = g_new0(DuaCtx, 1);
    if (!realpath(root_dir, ctx->root_path)) {
        snprintf(ctx->root_path, sizeof(ctx->root_path), "%s", root_dir);
    }
    g_free(root_dir);

    char *title = g_strdup_printf("Disk Usage (da) — %s", is_in_trash() ? "Trash" : ctx->root_path);
    ctx->dialog = gtk_dialog_new();
    gtk_window_set_transient_for(GTK_WINDOW(ctx->dialog), GTK_WINDOW(app.window));
    gtk_window_set_modal(GTK_WINDOW(ctx->dialog), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(ctx->dialog), TRUE);
    gtk_window_set_title(GTK_WINDOW(ctx->dialog), title);
    gtk_window_set_default_size(GTK_WINDOW(ctx->dialog), 820, 560);
    GdkGeometry dua_geom = {
        .min_width = 820, .min_height = 560,
        .max_width = 820, .max_height = 560
    };
    gtk_window_set_geometry_hints(GTK_WINDOW(ctx->dialog), NULL, &dua_geom,
                                  GDK_HINT_MIN_SIZE | GDK_HINT_MAX_SIZE);
    gtk_window_set_resizable(GTK_WINDOW(ctx->dialog), FALSE);
    g_free(title);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(ctx->dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 10);
    gtk_box_set_spacing(GTK_BOX(content), 8);

    GtkWidget *top_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    ctx->up_btn = gtk_button_new_with_label("Up (..)");
    gtk_widget_set_sensitive(ctx->up_btn, FALSE);
    ctx->path_lbl = gtk_label_new(ctx->root_path);
    gtk_label_set_ellipsize(GTK_LABEL(ctx->path_lbl), PANGO_ELLIPSIZE_START);
    gtk_widget_set_halign(ctx->path_lbl, GTK_ALIGN_FILL);
    gtk_label_set_xalign(GTK_LABEL(ctx->path_lbl), 0.0f);
    gtk_widget_set_hexpand(ctx->path_lbl, TRUE);

    gtk_box_pack_start(GTK_BOX(top_box), ctx->up_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(top_box), ctx->path_lbl, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(content), top_box, FALSE, FALSE, 0);

    ctx->store = gtk_list_store_new(DUA_NUM_COLS,
                                    GDK_TYPE_PIXBUF,
                                    G_TYPE_STRING,
                                    G_TYPE_STRING,
                                    G_TYPE_INT,
                                    G_TYPE_STRING,
                                    G_TYPE_STRING,
                                    G_TYPE_STRING,
                                    G_TYPE_BOOLEAN,
                                    G_TYPE_POINTER,
                                    G_TYPE_UINT64);
    ctx->tree_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(ctx->store));
    gtk_tree_view_set_enable_search(GTK_TREE_VIEW(ctx->tree_view), FALSE);

    GtkCellRenderer *r_icon = gtk_cell_renderer_pixbuf_new();
    GtkCellRenderer *r_name = gtk_cell_renderer_text_new();
    g_object_set(r_name, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
    GtkTreeViewColumn *col_name = gtk_tree_view_column_new();
    gtk_tree_view_column_set_title(col_name, "Name");
    gtk_tree_view_column_set_expand(col_name, TRUE);
    gtk_tree_view_column_pack_start(col_name, r_icon, FALSE);
    gtk_tree_view_column_pack_start(col_name, r_name, TRUE);
    gtk_tree_view_column_add_attribute(col_name, r_icon, "pixbuf", DUA_COL_ICON);
    gtk_tree_view_column_add_attribute(col_name, r_name, "text", DUA_COL_NAME);
    gtk_tree_view_append_column(GTK_TREE_VIEW(ctx->tree_view), col_name);

    GtkCellRenderer *r_sz = gtk_cell_renderer_text_new();
    gtk_cell_renderer_set_alignment(r_sz, 1.0, 0.5);
    GtkTreeViewColumn *col_sz = gtk_tree_view_column_new_with_attributes("Size", r_sz, "text", DUA_COL_SIZE_STR, NULL);
    gtk_tree_view_column_set_min_width(col_sz, 90);
    gtk_tree_view_append_column(GTK_TREE_VIEW(ctx->tree_view), col_sz);

    GtkCellRenderer *r_pct = gtk_cell_renderer_progress_new();
    GtkTreeViewColumn *col_pct = gtk_tree_view_column_new_with_attributes("Share", r_pct, "value", DUA_COL_PCT, "text", DUA_COL_PCT_STR, NULL);
    gtk_tree_view_column_set_min_width(col_pct, 150);
    gtk_tree_view_append_column(GTK_TREE_VIEW(ctx->tree_view), col_pct);

    GtkCellRenderer *r_items = gtk_cell_renderer_text_new();
    gtk_cell_renderer_set_alignment(r_items, 1.0, 0.5);
    GtkTreeViewColumn *col_items = gtk_tree_view_column_new_with_attributes("Items", r_items, "text", DUA_COL_ITEMS, NULL);
    gtk_tree_view_column_set_min_width(col_items, 75);
    gtk_tree_view_append_column(GTK_TREE_VIEW(ctx->tree_view), col_items);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), ctx->tree_view);
    gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 0);

    GtkWidget *bot_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    ctx->status_lbl = gtk_label_new("Scanning...");
    gtk_label_set_ellipsize(GTK_LABEL(ctx->status_lbl), PANGO_ELLIPSIZE_END);
    gtk_widget_set_halign(ctx->status_lbl, GTK_ALIGN_FILL);
    gtk_label_set_xalign(GTK_LABEL(ctx->status_lbl), 0.0f);
    GtkWidget *hint_lbl = gtk_label_new("Enter: Drill/Open  |  BackSpace: Up  |  r: Rescan  |  Ctrl+Enter: Reveal  |  Del: Trash  |  Esc: Close");
    gtk_label_set_ellipsize(GTK_LABEL(hint_lbl), PANGO_ELLIPSIZE_END);
    gtk_widget_set_halign(hint_lbl, GTK_ALIGN_END);
    gtk_box_pack_start(GTK_BOX(bot_box), ctx->status_lbl, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(bot_box), hint_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), bot_box, FALSE, FALSE, 0);

    g_signal_connect(ctx->up_btn, "clicked", G_CALLBACK(on_dua_up_clicked), ctx);
    g_signal_connect(ctx->tree_view, "row-activated", G_CALLBACK(on_dua_row_activated), ctx);
    g_signal_connect(ctx->dialog, "key-press-event", G_CALLBACK(on_dua_key_press), ctx);

    bool loaded = da_load_cache(ctx);
    bool fresh = loaded && da_cache_is_fresh(ctx->root_node);
    if (!fresh) {
        da_start_scan(ctx);
        ctx->need_cache_save = true;
        ctx->timer_id = g_timeout_add(120, dua_timer_tick, ctx);
    }
    dua_refresh_view(ctx, NULL);

    gtk_widget_show_all(ctx->dialog);
    gtk_widget_grab_focus(ctx->tree_view);
    gtk_dialog_run(GTK_DIALOG(ctx->dialog));

    ctx->closed = TRUE;
    if (ctx->timer_id > 0) {
        g_source_remove(ctx->timer_id);
        ctx->timer_id = 0;
    }
    da_stop_scan(ctx);
    gtk_widget_destroy(ctx->dialog);
    g_free(ctx->view);
    g_free(ctx->cur_files);
    fm_arena_free(&ctx->file_arena);
    da_free_all_arenas(ctx);
    g_free(ctx);
}

typedef struct {
    int action_idx;
    GtkWidget *btn;
} BindButtonCtx;

static gboolean on_capture_key_press(GtkWidget *dlg, GdkEventKey *ev, gpointer user_data) {
    if (ev->keyval == GDK_KEY_Control_L || ev->keyval == GDK_KEY_Control_R ||
        ev->keyval == GDK_KEY_Shift_L   || ev->keyval == GDK_KEY_Shift_R ||
        ev->keyval == GDK_KEY_Alt_L     || ev->keyval == GDK_KEY_Alt_R ||
        ev->keyval == GDK_KEY_Super_L   || ev->keyval == GDK_KEY_Super_R) {
        return TRUE;
    }

    BindButtonCtx *ctx = user_data;
    GdkModifierType mods = ev->state & gtk_accelerator_get_default_mod_mask();
    guint keyval = gdk_keyval_to_lower(ev->keyval);
    if (ev->keyval >= 0xFF00) keyval = ev->keyval;

    app.binds[ctx->action_idx].keyval = keyval;
    app.binds[ctx->action_idx].mods = mods;

    char *label = gtk_accelerator_get_label(keyval, mods);
    gtk_button_set_label(GTK_BUTTON(ctx->btn), label);
    g_free(label);

    save_config();
    gtk_widget_destroy(dlg);
    return TRUE;
}

static void on_bind_button_clicked(GtkButton *btn, gpointer user_data) {
    BindButtonCtx *ctx = user_data;
    GtkWidget *top = gtk_widget_get_toplevel(GTK_WIDGET(btn));
    GtkWidget *cap = gtk_dialog_new();
    gtk_window_set_transient_for(GTK_WINDOW(cap), GTK_WINDOW(top));
    gtk_window_set_modal(GTK_WINDOW(cap), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(cap), TRUE);
    gtk_window_set_title(GTK_WINDOW(cap), "Keybinding");

    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(cap));
    gtk_container_set_border_width(GTK_CONTAINER(area), 20);
    GtkWidget *lbl = gtk_label_new("Press desired key combination...");
    gtk_box_pack_start(GTK_BOX(area), lbl, TRUE, TRUE, 0);

    g_signal_connect(cap, "key-press-event", G_CALLBACK(on_capture_key_press), ctx);
    gtk_widget_show_all(cap);
    gtk_dialog_run(GTK_DIALOG(cap));
    if (GTK_IS_WIDGET(cap)) gtk_widget_destroy(cap);
}

static void open_settings_dialog(void) {
    GtkWidget *dlg = gtk_dialog_new();
    gtk_window_set_transient_for(GTK_WINDOW(dlg), GTK_WINDOW(app.window));
    gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_title(GTK_WINDOW(dlg), "Preferences");
    gtk_window_set_default_size(GTK_WINDOW(dlg), 480, 560);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);
    gtk_box_set_spacing(GTK_BOX(content), 10);

    GtkWidget *term_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *term_lbl = gtk_label_new("Terminal command:");
    GtkWidget *term_entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(term_entry), app.terminal_cmd);
    gtk_box_pack_start(GTK_BOX(term_box), term_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(term_box), term_entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(content), term_box, FALSE, FALSE, 0);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 16);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 6);

    BindButtonCtx *ctxs = g_new0(BindButtonCtx, ACT_COUNT);

    int valid_count = 0;
    for (int i = 0; i < ACT_COUNT; i++) {
        if (!app.binds[i].id) continue;

        GtkWidget *lbl = gtk_label_new(app.binds[i].label);
        gtk_widget_set_halign(lbl, GTK_ALIGN_START);
        gtk_widget_set_hexpand(lbl, TRUE);

        char *accel_lbl = gtk_accelerator_get_label(app.binds[i].keyval, app.binds[i].mods);
        GtkWidget *btn = gtk_button_new_with_label(accel_lbl ? accel_lbl : "");
        g_free(accel_lbl);

        ctxs[valid_count].action_idx = i;
        ctxs[valid_count].btn = btn;
        g_signal_connect(btn, "clicked", G_CALLBACK(on_bind_button_clicked), &ctxs[valid_count]);

        gtk_grid_attach(GTK_GRID(grid), lbl, 0, valid_count, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), btn, 1, valid_count, 1, 1);
        valid_count++;
    }

    gtk_container_add(GTK_CONTAINER(scroll), grid);
    gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 0);
    gtk_widget_show_all(dlg);

    gtk_dialog_run(GTK_DIALOG(dlg));

    g_free(app.terminal_cmd);
    app.terminal_cmd = g_strdup(gtk_entry_get_text(GTK_ENTRY(term_entry)));
    save_config();

    g_free(ctxs);
    gtk_widget_destroy(dlg);
}

static void refresh_custom_actions_list(GtkWidget *list_box);

static void on_edit_custom_action(GtkButton *btn, gpointer user_data) {
    CustomAction *ca = user_data;
    if (!ca) return;

    char *new_name = prompt_text("Edit Custom Action", "Action Name:", ca->name);
    if (!new_name) return;
    char *new_cmd = prompt_text("Edit Custom Action", "Shell Command (use %s for file):", ca->command);
    if (!new_cmd) {
        g_free(new_name);
        return;
    }

    g_free(ca->name);
    g_free(ca->command);
    ca->name = new_name;
    ca->command = new_cmd;
    save_config();

    GtkWidget *list_box = gtk_widget_get_ancestor(GTK_WIDGET(btn), GTK_TYPE_LIST_BOX);
    if (list_box) {
        refresh_custom_actions_list(list_box);
    }
}

static void on_delete_custom_action(GtkButton *btn, gpointer user_data) {
    CustomAction *ca = user_data;
    if (!ca) return;

    app.custom_actions = g_list_remove(app.custom_actions, ca);
    g_free(ca->name);
    g_free(ca->command);
    g_free(ca);
    save_config();

    GtkWidget *list_box = gtk_widget_get_ancestor(GTK_WIDGET(btn), GTK_TYPE_LIST_BOX);
    if (list_box) {
        refresh_custom_actions_list(list_box);
    }
}

static void on_move_custom_action_up(GtkButton *btn, gpointer user_data) {
    CustomAction *ca = user_data;
    GList *link = g_list_find(app.custom_actions, ca);
    if (!link || !link->prev) return;

    gpointer prev_data = link->prev->data;
    link->prev->data = link->data;
    link->data = prev_data;

    save_config();

    GtkWidget *list_box = gtk_widget_get_ancestor(GTK_WIDGET(btn), GTK_TYPE_LIST_BOX);
    if (list_box) {
        refresh_custom_actions_list(list_box);
    }
}

static void on_move_custom_action_down(GtkButton *btn, gpointer user_data) {
    CustomAction *ca = user_data;
    GList *link = g_list_find(app.custom_actions, ca);
    if (!link || !link->next) return;

    gpointer next_data = link->next->data;
    link->next->data = link->data;
    link->data = next_data;

    save_config();

    GtkWidget *list_box = gtk_widget_get_ancestor(GTK_WIDGET(btn), GTK_TYPE_LIST_BOX);
    if (list_box) {
        refresh_custom_actions_list(list_box);
    }
}

static void refresh_custom_actions_list(GtkWidget *list_box) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(list_box));
    for (GList *l = children; l != NULL; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    for (GList *l = app.custom_actions; l != NULL; l = l->next) {
        CustomAction *ca = l->data;

        GtkWidget *row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_container_set_border_width(GTK_CONTAINER(row_box), 4);

        char *esc_name = g_markup_escape_text(ca->name ? ca->name : "", -1);
        char *esc_cmd = g_markup_escape_text(ca->command ? ca->command : "", -1);
        char *txt = g_strdup_printf("<b>%s</b>\n<small>%s</small>", esc_name, esc_cmd);
        g_free(esc_name);
        g_free(esc_cmd);
        GtkWidget *lbl = gtk_label_new(NULL);
        gtk_label_set_markup(GTK_LABEL(lbl), txt);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        gtk_widget_set_halign(lbl, GTK_ALIGN_FILL);
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_widget_set_hexpand(lbl, TRUE);
        g_free(txt);

        GtkWidget *btn_up = gtk_button_new_from_icon_name("go-up", GTK_ICON_SIZE_BUTTON);
        GtkWidget *btn_down = gtk_button_new_from_icon_name("go-down", GTK_ICON_SIZE_BUTTON);
        GtkWidget *btn_edit = gtk_button_new_with_label("Edit");
        GtkWidget *btn_del = gtk_button_new_with_label("Delete");

        g_signal_connect(btn_up, "clicked", G_CALLBACK(on_move_custom_action_up), ca);
        g_signal_connect(btn_down, "clicked", G_CALLBACK(on_move_custom_action_down), ca);
        g_signal_connect(btn_edit, "clicked", G_CALLBACK(on_edit_custom_action), ca);
        g_signal_connect(btn_del, "clicked", G_CALLBACK(on_delete_custom_action), ca);

        gtk_box_pack_start(GTK_BOX(row_box), lbl, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(row_box), btn_up, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(row_box), btn_down, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(row_box), btn_edit, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(row_box), btn_del, FALSE, FALSE, 0);

        GtkWidget *row = gtk_list_box_row_new();
        gtk_container_add(GTK_CONTAINER(row), row_box);
        gtk_container_add(GTK_CONTAINER(list_box), row);
    }
    gtk_widget_show_all(list_box);
}

static void on_add_custom_action_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    GtkWidget *list_box = user_data;
    char *name = prompt_text("New Custom Action", "Action Name:", NULL);
    if (!name) return;
    char *cmd = prompt_text("New Custom Action", "Shell Command (use %s for file):", NULL);
    if (!cmd) {
        g_free(name);
        return;
    }

    CustomAction *ca = g_new0(CustomAction, 1);
    ca->name = name;
    ca->command = cmd;
    app.custom_actions = g_list_append(app.custom_actions, ca);
    save_config();

    refresh_custom_actions_list(list_box);
}

static void open_custom_actions_dialog(void) {
    GtkWidget *dlg = gtk_dialog_new();
    gtk_window_set_transient_for(GTK_WINDOW(dlg), GTK_WINDOW(app.window));
    gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_title(GTK_WINDOW(dlg), "Custom Actions Editor");
    gtk_window_set_default_size(GTK_WINDOW(dlg), 500, 420);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);
    gtk_box_set_spacing(GTK_BOX(content), 8);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *list_box = gtk_list_box_new();
    gtk_container_add(GTK_CONTAINER(scroll), list_box);
    gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 0);

    refresh_custom_actions_list(list_box);

    GtkWidget *add_btn = gtk_button_new_with_label("Add New Action");
    g_signal_connect(add_btn, "clicked", G_CALLBACK(on_add_custom_action_clicked), list_box);
    gtk_box_pack_start(GTK_BOX(content), add_btn, FALSE, FALSE, 0);

    gtk_widget_show_all(dlg);
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

static void on_sidebar_clicked(GtkButton *btn, gpointer user_data) {
    (void)btn;
    navigate_to((const char *)user_data, TRUE);
}

typedef struct {
    char *path;
    gboolean is_trash;
    gboolean is_mount;
    GMount *mount;
} SidebarCtx;

static void free_sidebar_ctx(gpointer data, GClosure *closure) {
    (void)closure;
    SidebarCtx *ctx = data;
    if (!ctx) return;
    g_free(ctx->path);
    if (ctx->mount) g_object_unref(ctx->mount);
    g_free(ctx);
}

static void closure_free_notify(gpointer data, GClosure *closure) {
    (void)closure;
    g_free(data);
}

static void on_sidebar_unpin(GtkMenuItem *item, gpointer data) {
    (void)item;
    SidebarCtx *ctx = data;
    if (ctx && ctx->path) {
        unpin_path_from_bookmarks(ctx->path);
    }
}

static void on_sidebar_empty_trash(GtkMenuItem *item, gpointer data) {
    (void)item; (void)data;
    empty_trash_fully();
}

static void on_sidebar_eject(GtkMenuItem *item, gpointer data) {
    (void)item;
    SidebarCtx *ctx = data;
    if (ctx && ctx->mount) {
        g_mount_eject_with_operation(ctx->mount, G_MOUNT_UNMOUNT_NONE, NULL, NULL, NULL, NULL);
        set_status("Ejected device");
        load_bookmarks();
    }
}

static gboolean on_sidebar_button_press(GtkWidget *widget, GdkEventButton *ev, gpointer data) {
    (void)widget;
    SidebarCtx *ctx = data;

    if (ev->type == GDK_BUTTON_PRESS && ev->button == 3) {
        gboolean is_default_system = (ctx->path && (g_strcmp0(ctx->path, g_get_home_dir()) == 0)) ||
                                     (ctx->path && (g_strcmp0(ctx->path, g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP) ? g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP) : "") == 0));

        if (is_default_system && !is_path_in_gtk_bookmarks(ctx->path)) {
            return TRUE;
        }

        GtkWidget *menu = gtk_menu_new();
        GtkWidget *item;

        if (ctx->is_trash) {
            item = gtk_menu_item_new_with_label("Empty Trash");
            g_signal_connect(item, "activate", G_CALLBACK(on_sidebar_empty_trash), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        } else if (ctx->is_mount && ctx->mount) {
            item = gtk_menu_item_new_with_label("Eject");
            g_signal_connect(item, "activate", G_CALLBACK(on_sidebar_eject), ctx);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        } else if (ctx->path) {
            item = gtk_menu_item_new_with_label("Unpin");
            g_signal_connect(item, "activate", G_CALLBACK(on_sidebar_unpin), ctx);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        }

        gtk_widget_show_all(menu);
        gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)ev);
        return TRUE;
    }
    return FALSE;
}

static void on_bookmark_drag_data_get(GtkWidget *widget, GdkDragContext *context, GtkSelectionData *selection_data, guint info, guint time, gpointer data) {
    (void)context; (void)info; (void)time;
    SidebarCtx *ctx = data;
    if (ctx && ctx->path) {
        gtk_selection_data_set(selection_data, gtk_selection_data_get_target(selection_data), 8, (const guchar *)ctx->path, strlen(ctx->path));
    } else {
        const char *name = gtk_widget_get_name(widget);
        if (name) gtk_selection_data_set(selection_data, gtk_selection_data_get_target(selection_data), 8, (const guchar *)name, strlen(name));
    }
}

static void on_bookmark_drag_data_received(GtkWidget *widget, GdkDragContext *context, gint x, gint y, GtkSelectionData *selection_data, guint info, guint time, gpointer data) {
    (void)context; (void)info; (void)time; (void)x;
    const guchar *src_data = gtk_selection_data_get_data(selection_data);
    if (!src_data) return;
    SidebarCtx *target_ctx = data;
    if (!target_ctx || !target_ctx->path) return;

    GtkAllocation alloc;
    gtk_widget_get_allocation(widget, &alloc);
    gboolean insert_after = (y > alloc.height / 2);

    char *bm_path = g_build_filename(g_get_user_config_dir(), "gtk-3.0", "bookmarks", NULL);
    if (!g_file_test(bm_path, G_FILE_TEST_EXISTS)) {
        g_free(bm_path);
        bm_path = g_build_filename(g_get_home_dir(), ".gtk-bookmarks", NULL);
    }

    char *content = NULL;
    if (g_file_get_contents(bm_path, &content, NULL, NULL)) {
        char **lines = g_strsplit(content, "\n", -1);
        GPtrArray *new_lines = g_ptr_array_new_with_free_func(g_free);
        char *src_uri = g_filename_to_uri((const char *)src_data, NULL, NULL);
        char *target_uri = g_filename_to_uri(target_ctx->path, NULL, NULL);

        char *moved_line = NULL;
        for (int i = 0; lines[i] != NULL; i++) {
            if (lines[i][0] == '\0') continue;
            if (src_uri && g_str_has_prefix(lines[i], src_uri)) {
                moved_line = g_strdup(lines[i]);
            } else {
                g_ptr_array_add(new_lines, g_strdup(lines[i]));
            }
        }

        if (moved_line) {
            GPtrArray *final_lines = g_ptr_array_new_with_free_func(g_free);
            gboolean inserted = FALSE;
            for (guint i = 0; i < new_lines->len; i++) {
                char *l = g_ptr_array_index(new_lines, i);
                if (!inserted && target_uri && g_str_has_prefix(l, target_uri)) {
                    if (!insert_after) {
                        g_ptr_array_add(final_lines, g_strdup(moved_line));
                        inserted = TRUE;
                    }
                    g_ptr_array_add(final_lines, g_strdup(l));
                    if (insert_after) {
                        g_ptr_array_add(final_lines, g_strdup(moved_line));
                        inserted = TRUE;
                    }
                } else {
                    g_ptr_array_add(final_lines, g_strdup(l));
                }
            }
            if (!inserted) {
                g_ptr_array_add(final_lines, g_strdup(moved_line));
            }

            FILE *fp = fopen(bm_path, "w");
            if (fp) {
                for (guint i = 0; i < final_lines->len; i++) {
                    fprintf(fp, "%s\n", (char *)g_ptr_array_index(final_lines, i));
                }
                fclose(fp);
            }
            g_ptr_array_free(final_lines, TRUE);
            g_free(moved_line);
        }

        g_free(src_uri);
        g_free(target_uri);
        g_ptr_array_free(new_lines, TRUE);
        g_strfreev(lines);
        g_free(content);
        load_bookmarks();
    }
    g_free(bm_path);
}

static void add_sidebar_item(const char *label, const char *path, const char *icon_name, gboolean is_trash, gboolean is_mount, GMount *mount) {
    if (!path && !is_trash && !is_mount) return;

    GtkWidget *btn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
    gtk_widget_set_halign(btn, GTK_ALIGN_FILL);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *img = gtk_image_new_from_icon_name(icon_name, GTK_ICON_SIZE_MENU);
    GtkWidget *lbl = gtk_label_new(label);
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);

    if (is_trash) {
        app.trash_sidebar_icon = img;
    }
    gtk_box_pack_start(GTK_BOX(box), img, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), lbl, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(btn), box);

    SidebarCtx *ctx = g_new0(SidebarCtx, 1);
    ctx->path = g_strdup(path);
    ctx->is_trash = is_trash;
    ctx->is_mount = is_mount;
    ctx->mount = mount ? g_object_ref(mount) : NULL;

    if (!is_trash && path) {
        g_signal_connect_data(btn, "clicked", G_CALLBACK(on_sidebar_clicked),
                              g_strdup(path), closure_free_notify, 0);
    } else if (is_trash) {
        g_signal_connect_data(btn, "clicked", G_CALLBACK(on_sidebar_clicked),
                              g_strdup("trash:///"), closure_free_notify, 0);
    } else if (is_mount && path) {
        g_signal_connect_data(btn, "clicked", G_CALLBACK(on_sidebar_clicked),
                              g_strdup(path), closure_free_notify, 0);
    }

    g_signal_connect_data(btn, "button-press-event", G_CALLBACK(on_sidebar_button_press),
                          ctx, (GClosureNotify)free_sidebar_ctx, 0);

    if (path && !is_trash && !is_mount) {
        static GtkTargetEntry targets[] = { { (gchar *) "STRING", 0, 0 } };
        gtk_drag_source_set(btn, GDK_BUTTON1_MASK, targets, 1, GDK_ACTION_MOVE);
        gtk_drag_dest_set(btn, GTK_DEST_DEFAULT_HIGHLIGHT | GTK_DEST_DEFAULT_ALL, targets, 1, GDK_ACTION_MOVE);
        g_signal_connect(btn, "drag-data-get", G_CALLBACK(on_bookmark_drag_data_get), ctx);
        g_signal_connect(btn, "drag-data-received", G_CALLBACK(on_bookmark_drag_data_received), ctx);
    }

    if (is_mount && app.mounts_box && GTK_IS_BOX(app.mounts_box)) {
        gtk_box_pack_start(GTK_BOX(app.mounts_box), btn, FALSE, FALSE, 0);
    } else {
        gtk_box_pack_start(GTK_BOX(app.bookmarks_box), btn, FALSE, FALSE, 0);
    }
}

static gboolean check_trash_has_items(void) {
    char *trash_files_dir = get_local_trash_files_dir();
    DIR *tdir = opendir(trash_files_dir);
    if (tdir) {
        gboolean has_items = FALSE;
        struct dirent *ent;
        while ((ent = readdir(tdir)) != NULL) {
            const char *name = ent->d_name;
            if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) continue;
            has_items = TRUE;
            break;
        }
        closedir(tdir);
        g_free(trash_files_dir);
        return has_items;
    }
    g_free(trash_files_dir);

    GFile *trash_root = g_file_new_for_uri("trash:///");
    GFileEnumerator *en = g_file_enumerate_children(
        trash_root, G_FILE_ATTRIBUTE_STANDARD_NAME,
        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL
    );
    if (en) {
        GFileInfo *info = g_file_enumerator_next_file(en, NULL, NULL);
        gboolean has = (info != NULL);
        if (info) g_object_unref(info);
        g_object_unref(en);
        g_object_unref(trash_root);
        return has;
    }
    g_object_unref(trash_root);
    return FALSE;
}

typedef struct {
    guint gen_id;
    gboolean has_items;
} TrashCheckResult;

static gboolean apply_trash_icon_idle(gpointer data) {
    TrashCheckResult *res = data;
    if (!app.is_quitting && res->gen_id == app.trash_check_gen &&
        app.trash_sidebar_icon && GTK_IS_IMAGE(app.trash_sidebar_icon)) {
        gtk_image_set_from_icon_name(GTK_IMAGE(app.trash_sidebar_icon),
                                     res->has_items ? "user-trash-full" : "user-trash",
                                     GTK_ICON_SIZE_MENU);
    }
    g_free(res);
    return G_SOURCE_REMOVE;
}

static gpointer trash_check_worker(gpointer data) {
    guint gen_id = GPOINTER_TO_UINT(data);
    gboolean has = check_trash_has_items();
    TrashCheckResult *res = g_new0(TrashCheckResult, 1);
    res->gen_id = gen_id;
    res->has_items = has;
    g_idle_add(apply_trash_icon_idle, res);
    return NULL;
}

static void start_async_trash_icon_check(void) {
    app.trash_check_gen++;
    GThread *t = g_thread_new("trash-check", trash_check_worker, GUINT_TO_POINTER(app.trash_check_gen));
    if (t) g_thread_unref(t);
}

typedef struct {
    char *name;
    char *path;
    GMount *mount;
} MountEntry;

typedef struct {
    guint gen_id;
    GList *entries;
} MountLoadResult;

static void free_mount_entry(gpointer data) {
    MountEntry *e = data;
    if (!e) return;
    g_free(e->name);
    g_free(e->path);
    if (e->mount) g_object_unref(e->mount);
    g_free(e);
}

static gboolean apply_mounts_idle(gpointer data) {
    MountLoadResult *res = data;
    if (!app.is_quitting && res->gen_id == app.bookmarks_gen &&
        app.mounts_box && GTK_IS_BOX(app.mounts_box)) {
        GList *children = gtk_container_get_children(GTK_CONTAINER(app.mounts_box));
        for (GList *l = children; l != NULL; l = l->next) {
            gtk_widget_destroy(GTK_WIDGET(l->data));
        }
        g_list_free(children);

        for (GList *l = res->entries; l != NULL; l = l->next) {
            MountEntry *e = l->data;
            add_sidebar_item(e->name, e->path, "drive-removable-media", FALSE, TRUE, e->mount);
        }
        gtk_widget_show_all(app.mounts_box);
    }
    g_list_free_full(res->entries, free_mount_entry);
    g_free(res);
    return G_SOURCE_REMOVE;
}

static gboolean fstab_should_skip(const struct mntent *ent) {
    if (!ent || !ent->mnt_dir || !ent->mnt_type) return TRUE;
    const char *dir = ent->mnt_dir;
    const char *type = ent->mnt_type;
    if (strcmp(dir, "/") == 0 || strcmp(dir, "none") == 0 || strcmp(dir, "swap") == 0) return TRUE;
    if (strcmp(dir, "/boot") == 0 || strcmp(dir, "/boot/efi") == 0 || strcmp(dir, "/efi") == 0) return TRUE;
    if (strcmp(dir, "/home") == 0 || strcmp(dir, "/var") == 0 || strcmp(dir, "/usr") == 0 || strcmp(dir, "/tmp") == 0) return TRUE;
    if (g_str_has_prefix(dir, "/proc") || g_str_has_prefix(dir, "/sys") || g_str_has_prefix(dir, "/dev") || g_str_has_prefix(dir, "/run")) return TRUE;
    if (strcmp(type, "swap") == 0 || strcmp(type, "proc") == 0 || strcmp(type, "sysfs") == 0 ||
        strcmp(type, "tmpfs") == 0 || strcmp(type, "devtmpfs") == 0 || strcmp(type, "devpts") == 0 ||
        strcmp(type, "cgroup") == 0 || strcmp(type, "cgroup2") == 0 || strcmp(type, "debugfs") == 0 ||
        strcmp(type, "pstore") == 0 || strcmp(type, "efivarfs") == 0 || strcmp(type, "securityfs") == 0 ||
        strcmp(type, "configfs") == 0 || strcmp(type, "fusectl") == 0 || strcmp(type, "none") == 0) {
        return TRUE;
    }
    return FALSE;
}

static gboolean mount_path_exists(GList *entries, const char *path) {
    for (GList *l = entries; l != NULL; l = l->next) {
        MountEntry *e = l->data;
        if (e->path && strcmp(e->path, path) == 0) return TRUE;
    }
    return FALSE;
}

static void start_async_mounts_load(void) {
    app.bookmarks_gen++;
    guint gen_id = app.bookmarks_gen;
    GList *entries = NULL;
    FILE *fp = setmntent("/etc/fstab", "r");
    if (fp) {
        struct mntent *ent;
        while ((ent = getmntent(fp)) != NULL) {
            if (fstab_should_skip(ent)) continue;
            if (!g_file_test(ent->mnt_dir, G_FILE_TEST_IS_DIR)) continue;
            if (mount_path_exists(entries, ent->mnt_dir)) continue;
            char *base = g_path_get_basename(ent->mnt_dir);
            MountEntry *e = g_new0(MountEntry, 1);
            e->name = (base && base[0] && strcmp(base, "/") != 0) ? base : g_strdup(ent->mnt_dir);
            if (e->name != base) g_free(base);
            e->path = g_strdup(ent->mnt_dir);
            e->mount = NULL;
            entries = g_list_prepend(entries, e);
        }
        endmntent(fp);
    }
    MountLoadResult *res = g_new0(MountLoadResult, 1);
    res->gen_id = gen_id;
    res->entries = g_list_reverse(entries);
    apply_mounts_idle(res);
}

static void load_bookmarks(void) {
    app.trash_sidebar_icon = NULL;
    app.mounts_box = NULL;
    if (!app.bookmarks_box) return;
    GList *children = gtk_container_get_children(GTK_CONTAINER(app.bookmarks_box));
    for (GList *l = children; l != NULL; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    add_sidebar_item("Home", g_get_home_dir(), "user-home", FALSE, FALSE, NULL);

    const char *desktop_path = g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP);
    char *fallback_desktop = NULL;
    if (!desktop_path) {
        fallback_desktop = g_build_filename(g_get_home_dir(), "Desktop", NULL);
        desktop_path = fallback_desktop;
    }
    add_sidebar_item("Desktop", desktop_path, "user-desktop", FALSE, FALSE, NULL);
    g_free(fallback_desktop);

    add_sidebar_item("Trash", "trash:///", "user-trash", TRUE, FALSE, NULL);
    start_async_trash_icon_check();

    app.mounts_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_pack_start(GTK_BOX(app.bookmarks_box), app.mounts_box, FALSE, FALSE, 0);
    start_async_mounts_load();

    GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(app.bookmarks_box), sep, FALSE, FALSE, 4);

    char *bm_path = g_build_filename(g_get_user_config_dir(), "gtk-3.0", "bookmarks", NULL);
    if (!g_file_test(bm_path, G_FILE_TEST_EXISTS)) {
        g_free(bm_path);
        bm_path = g_build_filename(g_get_home_dir(), ".gtk-bookmarks", NULL);
    }

    char *content = NULL;
    if (g_file_get_contents(bm_path, &content, NULL, NULL)) {
        char **lines = g_strsplit(content, "\n", -1);
        for (int i = 0; lines[i] != NULL; i++) {
            char *line = g_strstrip(lines[i]);
            if (*line == '\0' || *line == '#') continue;

            char *space = strchr(line, ' ');
            char *uri = space ? g_strndup(line, space - line) : g_strdup(line);
            char *custom_name = space ? g_strstrip(space + 1) : NULL;

            char *path = g_filename_from_uri(uri, NULL, NULL);
            if (path) {
                char *base = g_path_get_basename(path);
                add_sidebar_item((custom_name && *custom_name) ? custom_name : (base ? base : ""), path, "folder", FALSE, FALSE, NULL);
                g_free(base);
                g_free(path);
            }
            g_free(uri);
        }
        g_strfreev(lines);
        g_free(content);
    }
    g_free(bm_path);
    gtk_widget_show_all(app.bookmarks_box);
}

static void on_row_activated(GtkTreeView *tv, GtkTreePath *path, GtkTreeViewColumn *col, gpointer data) {
    (void)col; (void)data;
    GtkTreeModel *model = gtk_tree_view_get_model(tv);
    GtkTreeIter iter;
    if (!gtk_tree_model_get_iter(model, &iter, path)) return;

    char *full_path = NULL;
    gtk_tree_model_get(model, &iter, COL_FULL_PATH, &full_path, -1);
    if (full_path) {
        open_file_or_binary(full_path);
        g_free(full_path);
    }
}

static void on_icon_activated(GtkIconView *iv, GtkTreePath *path, gpointer data) {
    (void)data;
    GtkTreeModel *model = gtk_icon_view_get_model(iv);
    GtkTreeIter iter;
    if (!gtk_tree_model_get_iter(model, &iter, path)) return;

    char *full_path = NULL;
    gtk_tree_model_get(model, &iter, COL_FULL_PATH, &full_path, -1);
    if (full_path) {
        open_file_or_binary(full_path);
        g_free(full_path);
    }
}

static void on_selection_changed(gpointer data) {
    (void)data;
    update_status_bar_info();
}

static void on_path_activate(GtkEntry *entry, gpointer data) {
    (void)data;
    navigate_to(gtk_entry_get_text(entry), TRUE);
    if (app.view_mode == VIEW_MODE_LIST && app.tree_view && GTK_IS_WIDGET(app.tree_view)) {
        gtk_widget_grab_focus(app.tree_view);
    } else if (app.icon_view && GTK_IS_WIDGET(app.icon_view)) {
        gtk_widget_grab_focus(app.icon_view);
    }
}

static void process_quick_search_input(guint keyval) {
    if (keyval == GDK_KEY_BackSpace) {
        int len = strlen(app.search_query);
        if (len > 0) {
            while (len > 0) {
                len--;
                if ((app.search_query[len] & 0xC0) != 0x80) {
                    app.search_query[len] = '\0';
                    break;
                }
                app.search_query[len] = '\0';
            }
        }
    } else {
        gunichar uc = gdk_keyval_to_unicode(keyval);
        if (uc != 0 && g_unichar_isprint(uc)) {
            char buf[8] = {0};
            int bytes = g_unichar_to_utf8(uc, buf);
            if (strlen(app.search_query) + bytes < sizeof(app.search_query) - 1) {
                strcat(app.search_query, buf);
            }
        }
    }

    populate_view_from_entries();
}

static void start_path_entry_with_text(const char *initial_text) {
    if (!app.path_entry || !GTK_IS_ENTRY(app.path_entry)) return;
    if (app.search_query[0] != '\0') {
        app.search_query[0] = '\0';
        populate_view_from_entries();
    }
    gtk_widget_grab_focus(app.path_entry);
    gtk_entry_set_text(GTK_ENTRY(app.path_entry), initial_text ? initial_text : "");
    gtk_editable_set_position(GTK_EDITABLE(app.path_entry), -1);
}

static gboolean on_main_key_press(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w; (void)data;

    guint arrow = translate_ctrl_hjkl_to_arrow(ev);
    if (arrow != 0) {
        if (!gtk_widget_has_focus(app.path_entry)) {
            if (app.view_mode == VIEW_MODE_LIST && app.tree_view && GTK_IS_TREE_VIEW(app.tree_view)) {
                GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(app.tree_view));
                if ((arrow == GDK_KEY_Up || arrow == GDK_KEY_Down) && !gtk_tree_selection_count_selected_rows(sel)) {
                    GtkTreeIter iter;
                    if (app.list_store && GTK_IS_TREE_MODEL(app.list_store) && gtk_tree_model_get_iter_first(GTK_TREE_MODEL(app.list_store), &iter)) {
                        GtkTreePath *path = gtk_tree_model_get_path(GTK_TREE_MODEL(app.list_store), &iter);
                        gtk_tree_selection_select_path(sel, path);
                        gtk_tree_view_set_cursor(GTK_TREE_VIEW(app.tree_view), path, NULL, FALSE);
                        gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(app.tree_view), path, NULL, FALSE, 0, 0);
                        gtk_tree_path_free(path);
                        return TRUE;
                    }
                }
            } else if (app.view_mode == VIEW_MODE_ICONS && app.icon_view && GTK_IS_ICON_VIEW(app.icon_view)) {
                GList *selected = gtk_icon_view_get_selected_items(GTK_ICON_VIEW(app.icon_view));
                if (!selected) {
                    GtkTreeIter iter;
                    if (app.list_store && GTK_IS_TREE_MODEL(app.list_store) && gtk_tree_model_get_iter_first(GTK_TREE_MODEL(app.list_store), &iter)) {
                        GtkTreePath *path = gtk_tree_model_get_path(GTK_TREE_MODEL(app.list_store), &iter);
                        gtk_icon_view_select_path(GTK_ICON_VIEW(app.icon_view), path);
                        gtk_icon_view_set_cursor(GTK_ICON_VIEW(app.icon_view), path, NULL, FALSE);
                        gtk_icon_view_scroll_to_path(GTK_ICON_VIEW(app.icon_view), path, FALSE, 0, 0);
                        gtk_tree_path_free(path);
                        return TRUE;
                    }
                }
                g_list_free_full(selected, (GDestroyNotify)gtk_tree_path_free);
            }
        }

        GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(app.window));
        if (focus && GTK_IS_WIDGET(focus)) {
            dispatch_arrow_to_widget(focus, arrow);
        }
        return TRUE;
    }

    if (gtk_widget_has_focus(app.path_entry)) {
        if (ev->keyval == GDK_KEY_Escape) {
            gtk_entry_set_text(GTK_ENTRY(app.path_entry), app.current_dir);
            if (app.view_mode == VIEW_MODE_LIST && app.tree_view && GTK_IS_WIDGET(app.tree_view)) gtk_widget_grab_focus(app.tree_view);
            else if (app.icon_view && GTK_IS_WIDGET(app.icon_view)) gtk_widget_grab_focus(app.icon_view);
            return TRUE;
        }
        return FALSE;
    }

    if (ev->keyval == GDK_KEY_Escape) {
        if (app.search_query[0] != '\0') {
            app.search_query[0] = '\0';
            populate_view_from_entries();
            return TRUE;
        }
        if (clear_selection_if_any()) {
            return TRUE;
        }
    }

    if (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) {
        open_currently_selected();
        if (app.search_query[0] != '\0') {
            app.search_query[0] = '\0';
            populate_view_from_entries();
        }
        return TRUE;
    }

    if (ev->keyval == GDK_KEY_BackSpace) {
        if (app.search_query[0] != '\0') {
            process_quick_search_input(ev->keyval);
            return TRUE;
        }
    }

    if (ev->keyval == GDK_KEY_Up || ev->keyval == GDK_KEY_Down) {
        if (app.view_mode == VIEW_MODE_LIST && app.tree_view && GTK_IS_TREE_VIEW(app.tree_view)) {
            GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(app.tree_view));
            if (!gtk_tree_selection_count_selected_rows(sel)) {
                GtkTreeIter iter;
                if (app.list_store && GTK_IS_TREE_MODEL(app.list_store) && gtk_tree_model_get_iter_first(GTK_TREE_MODEL(app.list_store), &iter)) {
                    GtkTreePath *path = gtk_tree_model_get_path(GTK_TREE_MODEL(app.list_store), &iter);
                    gtk_tree_selection_select_path(sel, path);
                    gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(app.tree_view), path, NULL, FALSE, 0, 0);
                    gtk_tree_path_free(path);
                    return TRUE;
                }
            }
        } else if (app.view_mode == VIEW_MODE_ICONS && app.icon_view && GTK_IS_ICON_VIEW(app.icon_view)) {
            GList *selected = gtk_icon_view_get_selected_items(GTK_ICON_VIEW(app.icon_view));
            if (!selected) {
                GtkTreeIter iter;
                if (app.list_store && GTK_IS_TREE_MODEL(app.list_store) && gtk_tree_model_get_iter_first(GTK_TREE_MODEL(app.list_store), &iter)) {
                    GtkTreePath *path = gtk_tree_model_get_path(GTK_TREE_MODEL(app.list_store), &iter);
                    gtk_icon_view_select_path(GTK_ICON_VIEW(app.icon_view), path);
                    gtk_icon_view_scroll_to_path(GTK_ICON_VIEW(app.icon_view), path, FALSE, 0, 0);
                    gtk_tree_path_free(path);
                    return TRUE;
                }
            }
            g_list_free_full(selected, (GDestroyNotify)gtk_tree_path_free);
        }
        return FALSE;
    }

    GdkModifierType mods = ev->state & gtk_accelerator_get_default_mod_mask();
    guint keyval = (ev->keyval >= 0xFF00) ? ev->keyval : gdk_keyval_to_lower(ev->keyval);

    for (int i = 0; i < ACT_COUNT; i++) {
        if (!app.binds[i].id) continue;
        if (app.binds[i].keyval == keyval && app.binds[i].mods == mods) {
            execute_action((ActionId)i);
            return TRUE;
        }
    }

    if ((mods & (GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SUPER_MASK)) != 0) {
        return FALSE;
    }

    if (ev->keyval == GDK_KEY_slash) {
        start_path_entry_with_text("/");
        return TRUE;
    }

    if (ev->keyval == GDK_KEY_asciitilde) {
        start_path_entry_with_text("~/");
        return TRUE;
    }

    if (gdk_keyval_to_unicode(ev->keyval) != 0 && g_unichar_isprint(gdk_keyval_to_unicode(ev->keyval))) {
        process_quick_search_input(ev->keyval);
        return TRUE;
    }

    return FALSE;
}

static void on_main_window_destroy(GtkWidget *w, gpointer data) {
    (void)w; (void)data;
    app.is_quitting = TRUE;
    g_mutex_lock(&app.ffmpeg_mutex);
    g_cond_broadcast(&app.ffmpeg_cond);
    g_mutex_unlock(&app.ffmpeg_mutex);
    cancel_dir_load();
    cancel_status_dir_scan();
    if (app.dir_monitor_debounce_id > 0) {
        g_source_remove(app.dir_monitor_debounce_id);
        app.dir_monitor_debounce_id = 0;
    }
    if (app.scroll_thumb_debounce_id > 0) {
        g_source_remove(app.scroll_thumb_debounce_id);
        app.scroll_thumb_debounce_id = 0;
    }
    if (app.zoom_debounce_id > 0) {
        g_source_remove(app.zoom_debounce_id);
        app.zoom_debounce_id = 0;
    }
    app.window = NULL;
    app.mounts_box = NULL;
    app.trash_sidebar_icon = NULL;
    gtk_main_quit();
}

static gboolean scroll_thumb_debounce_cb(gpointer data) {
    (void)data;
    app.scroll_thumb_debounce_id = 0;
    if (!app.is_quitting) {
        schedule_visible_thumbnails();
    }
    return G_SOURCE_REMOVE;
}

static void on_scroll_value_changed(GtkAdjustment *adj, gpointer data) {
    (void)adj; (void)data;
    if (app.is_quitting) return;
    if (app.scroll_thumb_debounce_id > 0) {
        g_source_remove(app.scroll_thumb_debounce_id);
    }
    app.scroll_thumb_debounce_id = g_timeout_add(140, scroll_thumb_debounce_cb, NULL);
}

static void build_ui(void) {
    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app.window), "fm");
    gtk_window_set_default_size(GTK_WINDOW(app.window), 850, 600);
    g_signal_connect(app.window, "destroy", G_CALLBACK(on_main_window_destroy), NULL);
    g_signal_connect(app.window, "key-press-event", G_CALLBACK(on_main_key_press), NULL);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(app.window), vbox);

    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_container_set_border_width(GTK_CONTAINER(toolbar), 4);

    GtkWidget *btn_back  = gtk_button_new_from_icon_name("go-previous", GTK_ICON_SIZE_BUTTON);
    GtkWidget *btn_fwd   = gtk_button_new_from_icon_name("go-next", GTK_ICON_SIZE_BUTTON);
    GtkWidget *btn_up    = gtk_button_new_from_icon_name("go-up", GTK_ICON_SIZE_BUTTON);

    g_signal_connect_swapped(btn_back, "clicked", G_CALLBACK(execute_action), GINT_TO_POINTER(ACT_BACK));
    g_signal_connect_swapped(btn_fwd,  "clicked", G_CALLBACK(execute_action), GINT_TO_POINTER(ACT_FORWARD));
    g_signal_connect_swapped(btn_up,   "clicked", G_CALLBACK(execute_action), GINT_TO_POINTER(ACT_UP));

    app.path_entry = gtk_entry_new();
    g_signal_connect(app.path_entry, "activate", G_CALLBACK(on_path_activate), NULL);

    gtk_box_pack_start(GTK_BOX(toolbar), btn_back, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), btn_fwd,  FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), btn_up,   FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), app.path_entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), toolbar, FALSE, FALSE, 0);

    GtkWidget *main_paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_set_position(GTK_PANED(main_paned), 180);

    GtkWidget *bm_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(bm_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    app.bookmarks_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_container_set_border_width(GTK_CONTAINER(app.bookmarks_box), 4);
    gtk_container_add(GTK_CONTAINER(bm_scroll), app.bookmarks_box);
    load_bookmarks();

    app.list_store = gtk_list_store_new(NUM_COLS, GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN, G_TYPE_STRING);

    app.tree_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(app.list_store));
    gtk_tree_view_set_rubber_banding(GTK_TREE_VIEW(app.tree_view), TRUE);
    gtk_tree_view_set_enable_search(GTK_TREE_VIEW(app.tree_view), FALSE);

    GtkTreeSelection *tree_sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(app.tree_view));
    gtk_tree_selection_set_mode(tree_sel, GTK_SELECTION_MULTIPLE);
    g_signal_connect_swapped(tree_sel, "changed", G_CALLBACK(on_selection_changed), NULL);
    g_signal_connect(app.tree_view, "row-activated", G_CALLBACK(on_row_activated), NULL);

    GtkCellRenderer *icon_r = gtk_cell_renderer_pixbuf_new();
    GtkCellRenderer *name_r = gtk_cell_renderer_text_new();
    GtkTreeViewColumn *col_name = gtk_tree_view_column_new();
    gtk_tree_view_column_set_title(col_name, "Name");
    gtk_tree_view_column_set_expand(col_name, TRUE);
    gtk_tree_view_column_pack_start(col_name, icon_r, FALSE);
    gtk_tree_view_column_pack_start(col_name, name_r, TRUE);
    gtk_tree_view_column_add_attribute(col_name, icon_r, "pixbuf", COL_PIXBUF);
    gtk_tree_view_column_add_attribute(col_name, name_r, "markup", COL_DISPLAY_NAME);
    gtk_tree_view_append_column(GTK_TREE_VIEW(app.tree_view), col_name);

    GtkCellRenderer *size_r = gtk_cell_renderer_text_new();
    gtk_cell_renderer_set_alignment(size_r, 1.0, 0.5);
    GtkTreeViewColumn *col_size = gtk_tree_view_column_new_with_attributes("Size", size_r, "text", COL_SIZE, NULL);
    gtk_tree_view_column_set_min_width(col_size, 90);
    gtk_tree_view_append_column(GTK_TREE_VIEW(app.tree_view), col_size);

    GtkWidget *tree_scroll = gtk_scrolled_window_new(NULL, NULL);
    app.tree_scroll = tree_scroll;
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tree_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(tree_scroll), app.tree_view);
    g_signal_connect(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(tree_scroll)),
                     "value-changed", G_CALLBACK(on_scroll_value_changed), NULL);

    app.icon_view = gtk_icon_view_new_with_model(GTK_TREE_MODEL(app.list_store));

    gtk_icon_view_set_pixbuf_column(GTK_ICON_VIEW(app.icon_view), COL_PIXBUF);
    gtk_icon_view_set_markup_column(GTK_ICON_VIEW(app.icon_view), COL_DISPLAY_NAME);
    gtk_icon_view_set_selection_mode(GTK_ICON_VIEW(app.icon_view), GTK_SELECTION_MULTIPLE);

    GList *cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(app.icon_view));
    for (GList *l = cells; l != NULL; l = l->next) {
        if (GTK_IS_CELL_RENDERER_TEXT(l->data)) {
            g_object_set(G_OBJECT(l->data),
                         "wrap-mode", PANGO_WRAP_WORD_CHAR,
                         "wrap-width", 140,
                         "ellipsize", PANGO_ELLIPSIZE_NONE,
                         NULL);
        }
    }
    g_list_free(cells);

    gtk_icon_view_set_item_width(GTK_ICON_VIEW(app.icon_view), app.icon_size + 24);
    gtk_icon_view_set_row_spacing(GTK_ICON_VIEW(app.icon_view), 6);
    gtk_icon_view_set_column_spacing(GTK_ICON_VIEW(app.icon_view), 6);
    gtk_icon_view_set_margin(GTK_ICON_VIEW(app.icon_view), 6);

    g_signal_connect_swapped(app.icon_view, "selection-changed", G_CALLBACK(on_selection_changed), NULL);
    g_signal_connect_swapped(app.icon_view, "item-activated", G_CALLBACK(on_icon_activated), NULL);
    g_signal_connect_swapped(app.icon_view, "scroll-event", G_CALLBACK(on_view_scroll_event), NULL);

    {
        static GtkTargetEntry drag_targets[] = {
            { (gchar *)"text/uri-list", 0, 0 }
        };

        gtk_drag_dest_set(app.tree_view, GTK_DEST_DEFAULT_ALL, drag_targets, 1, GDK_ACTION_COPY | GDK_ACTION_MOVE);
        g_signal_connect(app.tree_view, "drag-data-received", G_CALLBACK(on_view_drag_data_received), NULL);

        gtk_drag_dest_set(app.icon_view, GTK_DEST_DEFAULT_ALL, drag_targets, 1, GDK_ACTION_COPY | GDK_ACTION_MOVE);
        g_signal_connect(app.icon_view, "drag-data-received", G_CALLBACK(on_view_drag_data_received), NULL);

        gtk_widget_add_events(app.tree_view, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
        g_signal_connect(app.tree_view, "button-press-event", G_CALLBACK(on_view_button_press), NULL);
        g_signal_connect(app.tree_view, "motion-notify-event", G_CALLBACK(on_view_motion_notify), NULL);
        g_signal_connect(app.tree_view, "button-release-event", G_CALLBACK(on_view_button_release), NULL);
        g_signal_connect(app.tree_view, "drag-data-get", G_CALLBACK(on_view_drag_data_get), NULL);

        gtk_widget_add_events(app.icon_view, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
        g_signal_connect(app.icon_view, "button-press-event", G_CALLBACK(on_view_button_press), NULL);
        g_signal_connect(app.icon_view, "motion-notify-event", G_CALLBACK(on_view_motion_notify), NULL);
        g_signal_connect(app.icon_view, "button-release-event", G_CALLBACK(on_view_button_release), NULL);
        g_signal_connect(app.icon_view, "drag-data-get", G_CALLBACK(on_view_drag_data_get), NULL);
    }

    GtkWidget *icon_scroll = gtk_scrolled_window_new(NULL, NULL);
    app.icon_scroll = icon_scroll;
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(icon_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(icon_scroll), app.icon_view);
    g_signal_connect(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(icon_scroll)),
                     "value-changed", G_CALLBACK(on_scroll_value_changed), NULL);

    app.content_stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(app.content_stack), tree_scroll, "list");
    gtk_stack_add_named(GTK_STACK(app.content_stack), icon_scroll, "icons");

    if (app.view_mode == VIEW_MODE_LIST) {
        gtk_stack_set_visible_child_name(GTK_STACK(app.content_stack), "list");
    } else {
        gtk_stack_set_visible_child_name(GTK_STACK(app.content_stack), "icons");
    }

    gtk_paned_pack1(GTK_PANED(main_paned), bm_scroll, FALSE, FALSE);
    gtk_paned_pack2(GTK_PANED(main_paned), app.content_stack, TRUE, FALSE);
    gtk_box_pack_start(GTK_BOX(vbox), main_paned, TRUE, TRUE, 0);

    app.status_label = gtk_label_new("");
    gtk_label_set_use_markup(GTK_LABEL(app.status_label), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(app.status_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_single_line_mode(GTK_LABEL(app.status_label), TRUE);
    gtk_widget_set_halign(app.status_label, GTK_ALIGN_FILL);
    gtk_label_set_xalign(GTK_LABEL(app.status_label), 0.0f);
    gtk_widget_set_hexpand(app.status_label, TRUE);
    gtk_widget_set_margin_start(app.status_label, 6);
    gtk_widget_set_margin_end(app.status_label, 6);
    gtk_widget_set_margin_bottom(app.status_label, 3);
    gtk_box_pack_start(GTK_BOX(vbox), app.status_label, FALSE, TRUE, 0);

    gtk_widget_show_all(app.window);

    gtk_icon_view_set_item_width(GTK_ICON_VIEW(app.icon_view), app.icon_size + 24);

    if (app.view_mode == VIEW_MODE_ICONS) {
        gtk_stack_set_visible_child_name(GTK_STACK(app.content_stack), "icons");
        gtk_widget_grab_focus(app.icon_view);
    } else {
        gtk_stack_set_visible_child_name(GTK_STACK(app.content_stack), "list");
        gtk_widget_grab_focus(app.tree_view);
    }
}

static gpointer pixbuf_warmup_worker(gpointer data) {
    (void)data;
    if (app.is_quitting) return NULL;
    g_slist_free(gdk_pixbuf_get_formats());
    g_mutex_lock(&app.pixbuf_mutex);
    GdkPixbufLoader *svg_warmup = gdk_pixbuf_loader_new_with_mime_type("image/svg+xml", NULL);
    if (svg_warmup) {
        gdk_pixbuf_loader_close(svg_warmup, NULL);
        g_object_unref(svg_warmup);
    }
    g_mutex_unlock(&app.pixbuf_mutex);
    return NULL;
}

static gboolean startup_deferred_idle(gpointer data) {
    (void)data;
    if (app.is_quitting) return G_SOURCE_REMOVE;
    if (app.startup_dir) {
        char *dir = app.startup_dir;
        app.startup_dir = NULL;
        navigate_to(dir, FALSE);
        g_free(dir);
    }
    GThread *wt = g_thread_new("pixbuf-warmup", pixbuf_warmup_worker, NULL);
    if (wt) g_thread_unref(wt);
    return G_SOURCE_REMOVE;
}

typedef struct {
    GtkWidget *window;
    GPtrArray *items;
    GPtrArray *cards;
    GPtrArray *icons;
    int selected_idx;
    gboolean accepted;
} DmenuCtx;

static void dmenu_update_selection(DmenuCtx *ctx, int new_idx) {
    if (!ctx->cards || ctx->cards->len == 0) return;
    int count = (int)ctx->cards->len;
    if (new_idx < 0) new_idx = count - 1;
    if (new_idx >= count) new_idx = 0;
    ctx->selected_idx = new_idx;
    for (int i = 0; i < count; i++) {
        GtkWidget *btn = g_ptr_array_index(ctx->cards, i);
        GtkStyleContext *sc = gtk_widget_get_style_context(btn);
        if (i == new_idx) {
            gtk_style_context_add_class(sc, "dmenu-card-selected");
        } else {
            gtk_style_context_remove_class(sc, "dmenu-card-selected");
        }
        GtkWidget *icon = g_ptr_array_index(ctx->icons, i);
        gtk_widget_queue_draw(icon);
    }
}

static gboolean on_dmenu_monitor_draw(GtkWidget *widget, cairo_t *cr, gpointer data) {
    DmenuCtx *ctx = data;
    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "dmenu-idx"));
    gboolean sel = (idx == ctx->selected_idx);

    GtkAllocation alloc;
    gtk_widget_get_allocation(widget, &alloc);
    double w = alloc.width;
    double h = alloc.height;

    double sw = (w > 96.0) ? 92.0 : (w - 8.0);
    double sh = sw * 0.60;
    double sx = (w - sw) * 0.5;
    double sy = (h - sh - 12.0) * 0.5;
    double r = 5.0;

    cairo_new_sub_path(cr);
    cairo_arc(cr, sx + sw - r, sy + r, r, -G_PI / 2.0, 0.0);
    cairo_arc(cr, sx + sw - r, sy + sh - r, r, 0.0, G_PI / 2.0);
    cairo_arc(cr, sx + r, sy + sh - r, r, G_PI / 2.0, G_PI);
    cairo_arc(cr, sx + r, sy + r, r, G_PI, 3.0 * G_PI / 2.0);
    cairo_close_path(cr);

    if (sel) {
        cairo_set_source_rgba(cr, 0.847, 0.478, 0.478, 0.16);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.847, 0.478, 0.478);
    } else {
        cairo_set_source_rgba(cr, 0.145, 0.137, 0.133, 0.90);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.48, 0.44, 0.41);
    }
    cairo_set_line_width(cr, 2.0);
    cairo_stroke(cr);

    double cx = w * 0.5;
    double base_y = sy + sh + 9.0;
    cairo_set_line_width(cr, 2.0);
    cairo_move_to(cr, cx, sy + sh);
    cairo_line_to(cr, cx, base_y);
    cairo_stroke(cr);
    cairo_move_to(cr, cx - 16.0, base_y);
    cairo_line_to(cr, cx + 16.0, base_y);
    cairo_stroke(cr);

    return FALSE;
}

static void on_dmenu_card_clicked(GtkButton *btn, gpointer data) {
    DmenuCtx *ctx = data;
    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "dmenu-idx"));
    ctx->selected_idx = idx;
    ctx->accepted = TRUE;
    gtk_main_quit();
}

static gboolean on_dmenu_card_enter(GtkWidget *widget, GdkEventCrossing *ev, gpointer data) {
    (void)ev;
    DmenuCtx *ctx = data;
    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "dmenu-idx"));
    dmenu_update_selection(ctx, idx);
    return FALSE;
}

static gboolean on_dmenu_key_press(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w;
    DmenuCtx *ctx = data;
    if (ev->keyval == GDK_KEY_Escape) {
        ctx->accepted = FALSE;
        gtk_main_quit();
        return TRUE;
    }
    if (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter || ev->keyval == GDK_KEY_space) {
        ctx->accepted = TRUE;
        gtk_main_quit();
        return TRUE;
    }
    if (ev->keyval == GDK_KEY_Left || ev->keyval == GDK_KEY_h || ev->keyval == GDK_KEY_Up || ev->keyval == GDK_KEY_k) {
        dmenu_update_selection(ctx, ctx->selected_idx - 1);
        return TRUE;
    }
    if (ev->keyval == GDK_KEY_Right || ev->keyval == GDK_KEY_l || ev->keyval == GDK_KEY_Down || ev->keyval == GDK_KEY_j || ev->keyval == GDK_KEY_Tab) {
        dmenu_update_selection(ctx, ctx->selected_idx + 1);
        return TRUE;
    }
    return FALSE;
}

static void fm_apply_theme_css(void) {
    static const char *css =
        "window, dialog, messagedialog, .background {"
        "  background-color: #1c2124;"
        "  color: #dcd5c9;"
        "  border: none;"
        "  border-radius: 0px;"
        "}"
        "headerbar, toolbar, .toolbar, statusbar, actionbar, .action-bar {"
        "  background-color: #23292d;"
        "  background-image: none;"
        "  color: #dcd5c9;"
        "  border-color: #374047;"
        "  box-shadow: none;"
        "}"
        "headerbar {"
        "  border-bottom: 1px solid #374047;"
        "}"
        "statusbar, .statusbar {"
        "  border-top: 1px solid #374047;"
        "  color: #9c9288;"
        "  font-size: 12px;"
        "}"
        "paned > separator {"
        "  background-color: #374047;"
        "  min-width: 1px;"
        "  min-height: 1px;"
        "}"
        "separator {"
        "  background-color: #374047;"
        "  min-width: 1px;"
        "  min-height: 1px;"
        "}"
        "scrolledwindow, viewport, frame > border {"
        "  background-color: #1c2124;"
        "  border-color: #374047;"
        "}"
        "treeview, treeview.view, iconview, iconview.view, list, .view {"
        "  background-color: #1c2124;"
        "  color: #dcd5c9;"
        "}"
        "treeview.view:hover, iconview.view:hover, row:hover {"
        "  background-color: transparent;"
        "  background-image: none;"
        "  color: #dcd5c9;"
        "  box-shadow: none;"
        "}"
        "treeview.view:selected, treeview.view:selected:focus,"
        "iconview.view:selected, iconview.view:selected:focus,"
        "row:selected, row:selected:focus,"
        ".view:selected, .view:selected:focus {"
        "  background-color: #3b2c2b;"
        "  color: #f3ece2;"
        "  border-color: #d87a7a;"
        "}"
        "treeview header button {"
        "  background-color: #23292d;"
        "  background-image: none;"
        "  color: #9c9288;"
        "  border: none;"
        "  border-right: 1px solid #374047;"
        "  border-bottom: 1px solid #374047;"
        "  padding: 5px 8px;"
        "  box-shadow: none;"
        "}"
        "treeview header button:hover {"
        "  background-color: #30383e;"
        "  color: #dcd5c9;"
        "}"
        "rubberband, .rubberband {"
        "  background-color: rgba(216, 122, 122, 0.16);"
        "  border: 1px solid #d87a7a;"
        "}"
        "button {"
        "  background-color: #2b3338;"
        "  background-image: none;"
        "  color: #dcd5c9;"
        "  border: 1px solid #374047;"
        "  border-radius: 6px;"
        "  box-shadow: none;"
        "}"
        "button:hover {"
        "  background-color: #332e2e;"
        "  border-color: #b46a6a;"
        "  color: #f0ebe2;"
        "}"
        "button:active, button:checked {"
        "  background-color: #3b2c2b;"
        "  border-color: #d87a7a;"
        "  color: #f3ece2;"
        "}"
        "button:disabled {"
        "  background-color: #1f2528;"
        "  color: #6d767c;"
        "  border-color: #2f373c;"
        "}"
        "button.flat {"
        "  background-color: transparent;"
        "  border-color: transparent;"
        "}"
        "button.flat:hover {"
        "  background-color: #2d353b;"
        "  border-color: #374047;"
        "}"
        "button.flat:active, button.flat:checked {"
        "  background-color: #3b2c2b;"
        "  border-color: #d87a7a;"
        "}"
        "button.suggested-action {"
        "  background-color: #d87a7a;"
        "  border-color: #d87a7a;"
        "  color: #1c2124;"
        "  font-weight: 600;"
        "}"
        "button.suggested-action:hover {"
        "  background-color: #e28d8d;"
        "  border-color: #e28d8d;"
        "}"
        "button.destructive-action {"
        "  background-color: #4c2727;"
        "  border-color: #d87a7a;"
        "  color: #f3dede;"
        "}"
        "entry {"
        "  background-color: #23292d;"
        "  background-image: none;"
        "  color: #dcd5c9;"
        "  caret-color: #d87a7a;"
        "  border: 1px solid #374047;"
        "  border-radius: 6px;"
        "  box-shadow: none;"
        "}"
        "entry:focus {"
        "  border-color: #d87a7a;"
        "  background-color: #272e33;"
        "}"
        "entry selection, label selection, textview text selection {"
        "  background-color: #d87a7a;"
        "  color: #1c2124;"
        "}"
        "menu, .menu, .csd menu, popover, .popover {"
        "  background-color: #23292d;"
        "  color: #dcd5c9;"
        "  border: 1px solid #374047;"
        "  border-radius: 8px;"
        "  padding: 4px;"
        "}"
        "menuitem, modelbutton {"
        "  color: #dcd5c9;"
        "  border-radius: 5px;"
        "  padding: 5px 10px;"
        "}"
        "menuitem:hover, modelbutton:hover {"
        "  background-color: #3b2c2b;"
        "  color: #f3ece2;"
        "}"
        "menuitem:disabled {"
        "  color: #6d767c;"
        "}"
        "menu separator {"
        "  background-color: #374047;"
        "  margin: 4px 6px;"
        "}"
        "scrollbar {"
        "  background-color: transparent;"
        "  border: none;"
        "}"
        "scrollbar trough {"
        "  background-color: transparent;"
        "  border: none;"
        "}"
        "scrollbar slider {"
        "  background-color: #424c54;"
        "  border-radius: 999px;"
        "  min-width: 6px;"
        "  min-height: 6px;"
        "  margin: 2px;"
        "}"
        "scrollbar slider:hover {"
        "  background-color: #b46a6a;"
        "}"
        "scrollbar slider:active {"
        "  background-color: #d87a7a;"
        "}"
        "notebook > header {"
        "  background-color: #23292d;"
        "  border-bottom: 1px solid #374047;"
        "}"
        "notebook > header tab {"
        "  background-color: transparent;"
        "  color: #9c9288;"
        "  border: none;"
        "  border-bottom: 2px solid transparent;"
        "  padding: 6px 12px;"
        "}"
        "notebook > header tab:hover {"
        "  color: #dcd5c9;"
        "  background-color: #293035;"
        "}"
        "notebook > header tab:checked {"
        "  color: #dcd5c9;"
        "  border-bottom-color: #d87a7a;"
        "  background-color: #2b2727;"
        "}"
        "notebook > stack {"
        "  background-color: #1c2124;"
        "}"
        "progressbar trough {"
        "  background-color: #2b3338;"
        "  border-radius: 999px;"
        "  min-height: 6px;"
        "}"
        "progressbar progress {"
        "  background-color: #d87a7a;"
        "  border-radius: 999px;"
        "  min-height: 6px;"
        "}"
        "checkbutton check, radiobutton radio {"
        "  background-color: #23292d;"
        "  border: 1px solid #4c5760;"
        "}"
        "checkbutton check:checked, radiobutton radio:checked {"
        "  background-color: #d87a7a;"
        "  border-color: #d87a7a;"
        "  color: #1c2124;"
        "}"
        "switch {"
        "  background-color: #30383e;"
        "  border: 1px solid #424c54;"
        "  border-radius: 999px;"
        "}"
        "switch:checked {"
        "  background-color: #d87a7a;"
        "  border-color: #d87a7a;"
        "}"
        "switch slider {"
        "  background-color: #dcd5c9;"
        "  border-radius: 999px;"
        "}"
        "tooltip, tooltip.background {"
        "  background-color: #23292d;"
        "  color: #dcd5c9;"
        "  border: 1px solid #374047;"
        "  border-radius: 6px;"
        "}"
        "label {"
        "  color: #dcd5c9;"
        "}"
        "label.dim-label {"
        "  color: #9c9288;"
        "}"
        "textview, textview text {"
        "  background-color: #1c2124;"
        "  color: #dcd5c9;"
        "}"
        "combobox button {"
        "  background-color: #2b3338;"
        "  color: #dcd5c9;"
        "  border: 1px solid #374047;"
        "}"
        "headerbar button.titlebutton, .titlebar button.titlebutton {  background-color: transparent;  background-image: none;  border: none;  border-radius: 999px;  box-shadow: none;  color: #dcd5c9;  min-width: 24px;  min-height: 24px;  padding: 0px;  margin: 0px 2px;}""headerbar button.titlebutton:hover, .titlebar button.titlebutton:hover {  background-color: #343d44;  border: none;  color: #f2f4f8;}""headerbar button.titlebutton.close, .titlebar button.titlebutton.close {  color: #dcd5c9;  background-color: transparent;  border: none;}""headerbar button.titlebutton.close:hover, .titlebar button.titlebutton.close:hover {  background-color: #d87a7a;  color: #1c2124;}""headerbar button.titlebutton image, .titlebar button.titlebutton image {  color: inherit;  -gtk-icon-shadow: none;}""infobar > revealer > box {"
        "  background-color: #3b2c2b;"
        "  color: #dcd5c9;"
        "  border-bottom: 1px solid #d87a7a;"
        "}";
    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, css, -1, NULL);
    GdkScreen *screen = gdk_screen_get_default();
    if (screen) {
        gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }
    g_object_unref(provider);
}

static void dmenu_apply_css(void) {
    static const char *css =
        "#dmenu-window {"
        "  background-color: #1c2124;"
        "  border: none;"
        "  border-radius: 0px;"
        "}"
        "#dmenu-title {"
        "  color: #dcd5c9;"
        "  font-size: 14px;"
        "  font-weight: 700;"
        "}"
        "#dmenu-card {"
        "  background-color: #23292d;"
        "  background-image: none;"
        "  border: 2px solid #374047;"
        "  border-radius: 8px;"
        "  padding: 16px 14px 12px 14px;"
        "  box-shadow: none;"
        "}"
        "#dmenu-card:hover {"
        "  background-color: #312c2c;"
        "  border-color: #b46a6a;"
        "}"
        "#dmenu-card.dmenu-card-selected {"
        "  background-color: #3b2c2b;"
        "  border-color: #d87a7a;"
        "}"
        "#dmenu-card-label {"
        "  color: #dcd5c9;"
        "  font-size: 13px;"
        "  font-weight: 600;"
        "}";
    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, css, -1, NULL);
    GdkScreen *screen = gdk_screen_get_default();
    if (screen) {
        gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }
    g_object_unref(provider);
}

static int run_dmenu_mode(const char *prompt) {
    GPtrArray *items = g_ptr_array_new_with_free_func(g_free);
    char *line = NULL;
    size_t cap = 0;
    ssize_t nread;
    while ((nread = getline(&line, &cap, stdin)) > 0) {
        while (nread > 0 && (line[nread - 1] == '\n' || line[nread - 1] == '\r')) {
            line[--nread] = '\0';
        }
        if (nread > 0) {
            g_ptr_array_add(items, g_strdup(line));
        }
    }
    free(line);

    if (items->len == 0) {
        g_ptr_array_free(items, TRUE);
        return 1;
    }

    g_set_prgname("fm-dmenu");
    dmenu_apply_css();

    DmenuCtx ctx = {0};
    ctx.items = items;
    ctx.cards = g_ptr_array_new();
    ctx.icons = g_ptr_array_new();
    ctx.selected_idx = 0;

    const char *title = (prompt && prompt[0]) ? prompt : "Select monitor";
    int cols = (items->len <= 3) ? (int)items->len : 3;
    int rows = ((int)items->len + cols - 1) / cols;
    int win_w = cols * 168 + (cols - 1) * 14 + 40;
    if (win_w < 360) win_w = 360;
    int win_h = rows * 134 + (rows - 1) * 14 + 78;

    ctx.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_widget_set_name(ctx.window, "dmenu-window");
    gtk_window_set_title(GTK_WINDOW(ctx.window), title);
    gtk_window_set_type_hint(GTK_WINDOW(ctx.window), GDK_WINDOW_TYPE_HINT_DIALOG);
    gtk_window_set_decorated(GTK_WINDOW(ctx.window), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(ctx.window), FALSE);
    gtk_window_set_position(GTK_WINDOW(ctx.window), GTK_WIN_POS_CENTER);
    gtk_window_set_default_size(GTK_WINDOW(ctx.window), win_w, win_h);
    gtk_widget_set_size_request(ctx.window, win_w, win_h);
    gtk_window_set_keep_above(GTK_WINDOW(ctx.window), TRUE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(ctx.window), TRUE);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_widget_set_margin_start(vbox, 20);
    gtk_widget_set_margin_end(vbox, 20);
    gtk_widget_set_margin_top(vbox, 18);
    gtk_widget_set_margin_bottom(vbox, 20);
    gtk_container_add(GTK_CONTAINER(ctx.window), vbox);

    GtkWidget *title_lbl = gtk_label_new(title);
    gtk_widget_set_name(title_lbl, "dmenu-title");
    gtk_label_set_xalign(GTK_LABEL(title_lbl), 0.5f);
    gtk_box_pack_start(GTK_BOX(vbox), title_lbl, FALSE, FALSE, 0);

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 14);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
    gtk_widget_set_halign(grid, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(grid, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(vbox), grid, TRUE, TRUE, 0);

    for (guint i = 0; i < items->len; i++) {
        const char *name = g_ptr_array_index(items, i);
        GtkWidget *btn = gtk_button_new();
        gtk_widget_set_name(btn, "dmenu-card");
        gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
        gtk_widget_set_can_focus(btn, FALSE);
        gtk_widget_set_size_request(btn, 168, 128);
        g_object_set_data(G_OBJECT(btn), "dmenu-idx", GINT_TO_POINTER((int)i));
        gtk_widget_add_events(btn, GDK_ENTER_NOTIFY_MASK);

        GtkWidget *cv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_set_valign(cv, GTK_ALIGN_CENTER);
        gtk_container_add(GTK_CONTAINER(btn), cv);

        GtkWidget *icon = gtk_drawing_area_new();
        gtk_widget_set_size_request(icon, 112, 74);
        g_object_set_data(G_OBJECT(icon), "dmenu-idx", GINT_TO_POINTER((int)i));
        g_signal_connect(icon, "draw", G_CALLBACK(on_dmenu_monitor_draw), &ctx);
        gtk_box_pack_start(GTK_BOX(cv), icon, FALSE, FALSE, 0);

        GtkWidget *lbl = gtk_label_new(name);
        gtk_widget_set_name(lbl, "dmenu-card-label");
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        gtk_box_pack_start(GTK_BOX(cv), lbl, FALSE, FALSE, 0);

        g_signal_connect(btn, "clicked", G_CALLBACK(on_dmenu_card_clicked), &ctx);
        g_signal_connect(btn, "enter-notify-event", G_CALLBACK(on_dmenu_card_enter), &ctx);

        g_ptr_array_add(ctx.cards, btn);
        g_ptr_array_add(ctx.icons, icon);

        gtk_grid_attach(GTK_GRID(grid), btn, (int)(i % (guint)cols), (int)(i / (guint)cols), 1, 1);
    }

    g_signal_connect(ctx.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(ctx.window, "key-press-event", G_CALLBACK(on_dmenu_key_press), &ctx);

    dmenu_update_selection(&ctx, 0);

    gtk_widget_show_all(ctx.window);
    gtk_main();

    int rc = 1;
    if (ctx.accepted && ctx.selected_idx >= 0 && (guint)ctx.selected_idx < items->len) {
        const char *chosen = g_ptr_array_index(items, (guint)ctx.selected_idx);
        fprintf(stdout, "%s\n", chosen);
        fflush(stdout);
        rc = 0;
    }

    g_ptr_array_free(ctx.icons, TRUE);
    g_ptr_array_free(ctx.cards, TRUE);
    g_ptr_array_free(items, TRUE);
    return rc;
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    gboolean dmenu_mode = FALSE;
    const char *dmenu_prompt = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dmenu") == 0 || strcmp(argv[i], "-dmenu") == 0) {
            dmenu_mode = TRUE;
        } else if ((strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--prompt") == 0) && i + 1 < argc) {
            dmenu_prompt = argv[++i];
        }
    }

    gtk_init(&argc, &argv);

    GtkSettings *settings = gtk_settings_get_default();
    if (settings) {
        g_object_set(settings, "gtk-application-prefer-dark-theme", TRUE, NULL);
    }

    if (dmenu_mode) {
        return run_dmenu_mode(dmenu_prompt);
    }

    pthread_mutex_init(&app.state_mutex, NULL);
    g_mutex_init(&app.pixbuf_mutex);
    g_mutex_init(&app.ffmpeg_mutex);
    g_cond_init(&app.ffmpeg_cond);

    app.thumb_result_queue = g_async_queue_new_full((GDestroyNotify)free_thumbnail_result);
    guint n_workers = g_get_num_processors();
    if (n_workers < 4) n_workers = 4;
    if (n_workers > 8) n_workers = 8;
    app.max_ffmpeg_count = (n_workers >= 6) ? 3 : 2;
    app.thread_pool = g_thread_pool_new(thumbnail_worker_thread, NULL, (gint)n_workers, FALSE, NULL);

    fm_apply_theme_css();
    load_config();
    build_ui();

    const char *start_dir = (argc > 1) ? argv[1] : g_get_home_dir();
    app.startup_dir = g_strdup(start_dir ? start_dir : "/");
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, startup_deferred_idle, NULL, NULL);

    gtk_main();

    cancel_status_dir_scan();

    if (app.dir_monitor) {
        g_file_monitor_cancel(app.dir_monitor);
        g_object_unref(app.dir_monitor);
    }

    if (app.thread_pool) {
        g_thread_pool_free(app.thread_pool, TRUE, TRUE);
    }

    if (app.row_idx_map) {
        g_hash_table_destroy(app.row_idx_map);
        app.row_idx_map = NULL;
    }

    if (app.thumb_queued_set) {
        g_hash_table_destroy(app.thumb_queued_set);
        app.thumb_queued_set = NULL;
    }

    if (app.entry_map) {
        g_hash_table_destroy(app.entry_map);
        app.entry_map = NULL;
    }

    if (app.icon_cache) {
        GHashTableIter iter;
        gpointer key, val;
        g_hash_table_iter_init(&iter, app.icon_cache);
        while (g_hash_table_iter_next(&iter, &key, &val)) {
            if (val) g_object_unref(val);
        }
        g_hash_table_destroy(app.icon_cache);
        app.icon_cache = NULL;
    }
    g_free(app.startup_dir);

    if (app.thumb_result_queue) {
        g_async_queue_unref(app.thumb_result_queue);
        app.thumb_result_queue = NULL;
    }

    g_free(app.current_dir);
    g_free(app.pending_select_path);
    g_free(app.cached_free_space_dir);
    g_free(app.cached_free_space_str);

    g_list_free_full(app.current_entries, free_dir_entry_item);
    g_cond_clear(&app.ffmpeg_cond);
    g_mutex_clear(&app.ffmpeg_mutex);
    g_mutex_clear(&app.pixbuf_mutex);
    pthread_mutex_destroy(&app.state_mutex);

    return 0;
}