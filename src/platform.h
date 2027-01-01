// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "protocol.h"

// The Makefile links one implementation. Shared code never dereferences native views.
#define WORLD "hax.controls"
typedef struct {
    int id;
    void *view; // Backend-owned native view
    GQueue events;
    int seq;
    char *load_error;
    gboolean pinned, manifest, app_menu;
    JsonObject *pwa;
#ifdef HAX_GTK
    struct _GtkWidget *label, *icon, *close;
#endif
} Tab;

Tab *current_tab(void);
Tab *find_tab(int id);
Tab *new_tab(const char *url, void *related);
void focus_tab(Tab *tab);
void close_tab(Tab *tab);
void load_url(Tab *tab, const char *url);
gboolean web_url(const char *url);
JsonObject *tab_info(Tab *tab);
JsonObject *list_tabs(void);
gboolean user_busy(void);
void handoff(void);
void show_action(const char *method, int id);
void control_start(const char *path, gboolean paused, gboolean allow_eval);
void control_pause(gboolean paused);
void control_closed(int id);

typedef struct {
    void *context;
    gboolean paused, quitting, private_mode, dialog;
    char *dir, *home, *script, *profile, *config, *executable;
    int last_id, last_window;
    GList *windows;
    GQueue closed, messages;
} Browser;
extern Browser browser;
char *resource(const char *path);
const char *uri(Tab *t);
void notice(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
void prompt(const char *initial);
void open_input(const char *input, gboolean fresh);
void show_page(const char *title, const char *html);
Tab *restore_tab(JsonObject *state);
JsonObject *save_tab(Tab *t, gboolean history);
void library_init(void);
void visit(Tab *tab);
JsonObject *library_query(const char *kind, const char *text, int offset);
gboolean library_command(const char *cmd, const char *args, gboolean fresh);
void library_complete(const char *cmd, const char *query);
void suggest(const char *value, const char *detail);
JsonObject *downloads(void);
void download_url(const char *url);
gboolean cancel_download(int id);
JsonObject *pwa_finish(GObject *source, GAsyncResult *res);
JsonObject *pwa_install(JsonObject *info);
JsonObject *pwa_manage(const char *method, const char *query);
void pwa_query(Tab *tab, gboolean with_icon, GCancellable *cancel, GAsyncReadyCallback callback,
               gpointer data);

const char *tab_title(Tab *tab);
void record(Tab *tab, const char *type, const char *detail, int status);
gboolean view_loading(Tab *tab);
gboolean view_back(Tab *tab);
gboolean view_forward(Tab *tab);
void view_reload(Tab *tab);
void view_stop(Tab *tab);
void view_zoom(Tab *tab, double level);
void view_press(Tab *tab, const char *key);
gboolean view_pointer(Tab *tab, JsonObject *args);

// Complete exactly once on the UI thread, including on cancellation. The callback
// owns the result (NULL on failure). The error string is borrowed for the call.
typedef void (*ViewReply)(JsonObject *result, const char *error, gpointer data);
void view_evaluate(Tab *tab, const char *script, gboolean page_world, GCancellable *cancel,
                   ViewReply done, gpointer data);
void view_capture(Tab *tab, GCancellable *cancel, ViewReply done, gpointer data);

gboolean pwa_in_scope(Tab *tab);
gboolean pwa_available(Tab *tab);
void pwa_prompt(void);
void pwa_command(const char *cmd, const char *args);
void pwa_complete(const char *query);
JsonObject *pwa_validate(JsonObject *result, gboolean same_view);
char *pwa_record_path(const char *id, const char *ext);
gboolean launcher_save(JsonObject *info, const char *icon, GError **error);
gboolean launcher_remove(JsonObject *info);
Tab *launcher_open(JsonObject *info, const char *icon);
void install_ready(GObject *source, GAsyncResult *res, gpointer prompt_user);
char *app_logo(const char *id, const char *name);
void show_text(const char *title, const char *content);
gboolean pwa_valid_id(const char *id);

void dispatch_command(const char *line, int count, gboolean normal);
void execute_action(const char *line, int count);
void remember_action(const char *line);
void choose_register(const char *cmd);
void new_window(void);
gboolean session(const char *operation, const char *name, gboolean history);
void settings_init(void);
const char *setting(const char *name);
gboolean enabled(const char *key);
const char *binding(const char *mode_name, const char *key, gboolean *partial);
const char *alias(const char *name);
char *search_url(const char *input);
gboolean configure(const char *cmd, const char *args);
void settings_complete(const char *name);
const char *scoped(const char *key, const char *url);
void apply_all(void);
void session_collect(JsonObject *state, JsonArray *tabs, gboolean history);
char *filter_json(void);
char **filter_sources(void);
char *filter_path(const char *source);
