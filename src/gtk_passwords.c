// SPDX-License-Identifier: GPL-3.0-or-later
#include "browser.h"

char *password_site(Tab *tab) {
    if (!tab || browser.private_mode || !web_url(uri(tab))) return NULL;
    WebKitSecurityOrigin *origin = webkit_security_origin_new_for_uri(uri(tab));
    const char *host = webkit_security_origin_get_host(origin);
    const char *scheme = webkit_security_origin_get_protocol(origin);
    gboolean local = host && (eq(host, "localhost") || eq(host, "127.0.0.1") ||
                              eq(host, "[::1]") || eq(host, "::1"));
    char *name = scheme && (eq(scheme, "https") || (local && eq(scheme, "http")))
                     ? webkit_security_origin_to_string(origin)
                     : NULL;
    webkit_security_origin_unref(origin);
    return name;
}

gboolean password_confirm(const char *action, const char *origin) {
    if (browser.dialog || !win) return FALSE;
    browser.dialog = TRUE;
    GtkWidget *dialog = gtk_message_dialog_new(
        GTK_WINDOW(app.window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s password for %s?", action, origin);
    gtk_window_set_title(GTK_WINDOW(dialog), "Haxbrowser Passwords");
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
        "Profile %s\nOne login is kept per site in this profile.", browser.profile);
    gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL, action,
                           GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
    gboolean approved = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK;
    gtk_widget_destroy(dialog);
    browser.dialog = FALSE;
    return approved;
}

static char *field(JSCValue *message, const char *key) {
    g_autoptr(JSCValue) value = jsc_value_object_get_property(message, key);
    return jsc_value_is_string(value) ? jsc_value_to_string(value) : g_strdup("");
}

typedef struct {
    WebKitScriptMessageReply *reply;
    JSCContext *context;
} Reply;

static void respond(gpointer data, const char *login) {
    g_autofree Reply *pending = data;
    g_autoptr(JSCValue) value = login ? jsc_value_new_string(pending->context, login)
                                      : jsc_value_new_null(pending->context);
    webkit_script_message_reply_return_value(pending->reply, value);
    webkit_script_message_reply_unref(pending->reply);
    g_object_unref(pending->context);
}

static gboolean received(WebKitUserContentManager *manager, JSCValue *message,
                         WebKitScriptMessageReply *reply, Tab *tab) {
    (void)manager;
    g_autofree char *sender = field(message, "origin");
    g_autofree char *op = field(message, "op");
    g_autoptr(JSCValue) manual = jsc_value_object_get_property(message, "manual");
    char *candidate = eq(op, "save") ? field(message, "login") : NULL;
    Reply *pending = g_new(Reply, 1);
    pending->reply = webkit_script_message_reply_ref(reply);
    pending->context = g_object_ref(jsc_value_get_context(message));
    password_message(tab, sender, op, jsc_value_to_boolean(manual), candidate, respond, pending);
    password_free(candidate);
    return TRUE;
}

void passwords_attach(Tab *tab) {
    if (browser.private_mode) return;
    WebKitUserContentManager *manager = webkit_web_view_get_user_content_manager(tab->view);
    if (webkit_user_content_manager_register_script_message_handler_with_reply(
            manager, "login", PASSWORD_WORLD))
        g_signal_connect(manager, "script-message-with-reply-received::login",
                         G_CALLBACK(received), tab);
    if (!enabled("content.passwords")) return;
    g_autofree char *js = resource("/hax/passwords.js");
    WebKitUserScript *script = webkit_user_script_new_for_world(
        js, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
        PASSWORD_WORLD, NULL, NULL);
    webkit_user_content_manager_add_script(manager, script);
    webkit_user_script_unref(script);
}

void password_invoke(Tab *tab, const char *code) {
    webkit_web_view_evaluate_javascript(tab->view, code, -1, PASSWORD_WORLD, NULL, NULL, NULL, NULL);
}

void password_clear_views(void) {
    for (GList *node = browser.windows; node; node = node->next) {
        Window *w = node->data;
        for (int i = 0; i < gtk_notebook_get_n_pages(GTK_NOTEBOOK(w->book)); i++) {
            GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(w->book), i);
            password_invoke(g_object_get_data(G_OBJECT(page), "tab"), "globalThis.loginAction?.('clear')");
        }
    }
}
