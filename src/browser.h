// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "platform.h"
#include <webkit2/webkit2.h>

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

extern Window *win;
#define app (*win)
GtkNotebook *book(void);
Tab *at(int n);
void status(const char *message);
void mode(Mode next);
void refresh(void);
void command(const char *line);
void run_command(const char *line, int count);
void script(Tab *t, const char *js);
void move_tab(Tab *tab, Window *target);
void quit_browser(gboolean save);
void tab_update(Tab *t);
void settings_apply(Tab *tab, const char *url);
void settings_window(Window *window);
void commands_init(void);
void commands_attach(void);
gboolean keypress(GtkWidget *window, GdkEventKey *event, Window *owner);
void download_init(void);
void download_command(const char *cmd, const char *args);
void extensions_init(void);
void extensions_attach(Tab *t);
void extensions_reload(void);
void extension_command(const char *cmd, const char *args);
void settings_context(void);
void toggle_agent(void);
#ifdef HAX_PASSWORDS
void passwords_attach(Tab *tab);
void passwords_resume(void);
void password_command(const char *cmd);
#endif
