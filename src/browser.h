// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "protocol.h"
#include <webkit2/webkit2.h>

#define WORLD "hax.controls"
typedef struct {
    int id;
    WebKitWebView *view;
    GtkWidget *label, *icon;
    GQueue events;
    int seq;
    char *load_error;
    gboolean pinned, manifest, app_menu;
    JsonObject *pwa;
    GtkWidget *close;
} Tab;

Tab *current_tab(void);
Tab *find_tab(int id);
Tab *new_tab(const char *url, WebKitWebView *related);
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

typedef enum { NORMAL, INSERT, COMMAND, HINT, CARET, PASS, REGISTER } Mode;
typedef struct {
    GtkWidget *window, *book, *entry, *bar, *status, *mode_label, *action, *agent, *completion, *install;
    Mode mode;
    gboolean fullscreen, filling;
    int id, previous, selected, index, hist_index;
    guint count, reset;
    char prefix[128], *last, *hint, *reg_action, *draft;
    GPtrArray *suggestions;
} Window;

typedef struct {
    WebKitWebContext *context;
    gboolean paused, quitting, private_mode, dialog;
    char *dir, *home, *script, *profile, *config, *executable;
    int last_id, last_window;
    GList *windows;
    GQueue closed, messages;
} Browser;
extern Browser browser;
extern Window *win;
#define app (*win)
char *resource(const char *path);
GtkNotebook *book(void);
Tab *at(int n);
const char *uri(Tab *t);
void status(const char *message);
void notice(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
void mode(Mode next);
void refresh(void);
void prompt(const char *initial);
void command(const char *line);
void run_command(const char *line, int count);
void script(Tab *t, const char *js);
void open_input(const char *input, gboolean fresh);
void new_window(void);
void move_tab(Tab *tab, Window *target);
void show_text(const char *title, const char *content);
void show_page(const char *title, const char *html);
void quit_browser(gboolean save);
void tab_update(Tab *t);
Tab *restore_tab(JsonObject *state);
JsonObject *save_tab(Tab *t, gboolean history);
gboolean session(const char *operation, const char *name, gboolean history);
void settings_init(void);
const char *setting(const char *name);
gboolean enabled(const char *key);
const char *binding(const char *mode_name, const char *key, gboolean *partial);
const char *alias(const char *name);
char *search_url(const char *input);
void settings_apply(Tab *tab, const char *url);
void settings_window(Window *window);
gboolean configure(const char *cmd, const char *args);
void settings_complete(const char *name);
void library_init(void);
void visit(Tab *tab);
JsonObject *library_query(const char *kind, const char *text, int offset);
gboolean library_command(const char *cmd, const char *args, gboolean fresh);
void library_complete(const char *cmd, const char *query);
void suggest(const char *value, const char *detail);
void commands_init(void);
void commands_attach(void);
gboolean keypress(GtkWidget *window, GdkEventKey *event, Window *owner);
void download_init(void);
JsonObject *downloads(void);
void download_command(const char *cmd, const char *args);
void download_url(const char *url);
void extensions_init(void);
void extensions_attach(Tab *t);
void extensions_reload(void);
void extension_command(const char *cmd, const char *args);
void settings_context(void);
void toggle_agent(void);
const char *scoped(const char *key, const char *url);
gboolean cancel_download(int id);
gboolean pwa_in_scope(Tab *tab);
gboolean pwa_available(Tab *tab);
void pwa_query(Tab *tab, gboolean with_icon, GCancellable *cancel, GAsyncReadyCallback callback,
               gpointer data);
JsonObject *pwa_finish(GObject *source, GAsyncResult *res);
JsonObject *pwa_install(JsonObject *info);
JsonObject *pwa_manage(const char *method, const char *query);
void pwa_prompt(void);
void pwa_command(const char *cmd, const char *args);
void pwa_complete(const char *query);
