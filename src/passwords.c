// SPDX-License-Identifier: GPL-3.0-or-later
#include "browser.h"
#include <libsecret/secret.h>

#define PASSWORD_WORLD "hax.passwords"

// Keyring labels and search attributes are public metadata. Both form values
// belong in the secret, separated by a newline (single-line HTML inputs).
static const SecretSchema schema = {
    .name = "org.haxbrowser.Login",
    .attributes = {{"profile", SECRET_SCHEMA_ATTRIBUTE_STRING}, {"origin", SECRET_SCHEMA_ATTRIBUTE_STRING}}
};
#define ATTRIBUTES(origin) "profile", browser.profile, "origin", (origin), NULL

typedef struct {
    int tab;
    char *origin, *candidate;
    gboolean manual;
    WebKitScriptMessageReply *reply;
    JSCContext *context;
    guint epoch;
} Request;

static guint epoch;

static void release(Request *request) {
    if (request->reply) webkit_script_message_reply_unref(request->reply);
    g_clear_object(&request->context);
    if (request->candidate) secret_password_free(request->candidate);
    g_free(request->origin);
    g_free(request);
}

static char *site(Tab *tab) {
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

static gboolean confirm(const char *action, const char *origin) {
    if (browser.dialog || !win) return FALSE;
    browser.dialog = TRUE;
    GtkWidget *dialog = gtk_message_dialog_new(
        GTK_WINDOW(app.window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s password for %s?", action, origin);
    gtk_window_set_title(GTK_WINDOW(dialog), "Haxbrowser Passwords");
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
        "Desktop keyring · Profile %s\nOne login is kept per site in this profile.", browser.profile);
    gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL, action,
                           GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
    gboolean approved = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK;
    gtk_widget_destroy(dialog);
    browser.dialog = FALSE;
    return approved;
}

static void saved(GObject *source, GAsyncResult *result, gpointer data) {
    (void)source;
    (void)data;
    if (secret_password_store_finish(result, NULL))
        notice("Login saved in desktop keyring");
    else
        notice("Login not saved. Check that your desktop keyring is unlocked.");
}

static void forgotten(GObject *source, GAsyncResult *result, gpointer data) {
    (void)source;
    (void)data;
    g_autoptr(GError) error = NULL;
    gboolean removed = secret_password_clear_finish(result, &error);
    if (error)
        notice("Could not remove login from desktop keyring");
    else
        notice("%s", removed ? "Saved login removed" : "No unlocked login found");
}

static void looked_up(GObject *source, GAsyncResult *result, gpointer data) {
    (void)source;
    Request *request = data;
    g_autoptr(GError) error = NULL;
    char *stored = secret_password_lookup_nonpageable_finish(result, &error);
    Tab *tab = current_tab();
    if (!tab || tab->id != request->tab || !browser.paused || request->epoch != epoch ||
        !enabled("content.passwords") || browser.dialog || browser.quitting)
        goto done;
    if (error) {
        notice("Desktop keyring unavailable. Check that it is unlocked.");
    } else if (request->candidate) {
        // A submission can redirect before the lookup finishes. The save
        // prompt and the keyring item always refer to the submitting origin.
        if (stored && eq(stored, request->candidate)) {
            if (request->manual) notice("Login already saved");
        } else if (confirm(stored ? "Update" : "Save", request->origin)) {
            g_autofree char *label =
                g_strdup_printf("Haxbrowser [%s] %s", browser.profile, request->origin);
            secret_password_store(&schema, SECRET_COLLECTION_DEFAULT, label, request->candidate,
                                  NULL, saved, NULL, ATTRIBUTES(request->origin));
        }
    } else if (stored) {
        g_autofree char *now = site(tab);
        if (!now || !eq(now, request->origin)) goto done;
        // Reply only to the originating isolated script, never evaluate the
        // password as source or pass it through command history or agent IPC.
        g_autoptr(JSCValue) value = jsc_value_new_string(request->context, stored);
        webkit_script_message_reply_return_value(request->reply, value);
    } else if (request->manual) {
        notice("No saved login for this site");
    }
done:
    if (stored) secret_password_free(stored);
    release(request);
}

static char *field(JSCValue *message, const char *key) {
    g_autoptr(JSCValue) value = jsc_value_object_get_property(message, key);
    return jsc_value_is_string(value) ? jsc_value_to_string(value) : g_strdup("");
}

static gboolean received(WebKitUserContentManager *manager, JSCValue *message,
                         WebKitScriptMessageReply *reply, Tab *tab) {
    (void)manager;
    if (browser.dialog || browser.quitting || tab != current_tab() || !enabled("content.passwords"))
        return TRUE;
    g_autofree char *origin = site(tab);
    g_autofree char *sender = field(message, "origin");
    if (!origin || !eq(sender, origin)) return TRUE;
    g_autofree char *op = field(message, "op");
    if (eq(op, "edit")) {
        if (!browser.paused) handoff();
        return TRUE;
    }
    if (!browser.paused) {
        if (eq(op, "fill")) notice("Pause agent control with F8 to use saved logins");
        return TRUE;
    }
    if (eq(op, "missing")) {
        notice("No compatible login found. Check the fields and form destination.");
        return TRUE;
    }
    if (!eq(op, "save") && !eq(op, "fill")) return TRUE;
    Request *request = g_new0(Request, 1);
    request->tab = tab->id;
    request->origin = g_steal_pointer(&origin);
    request->epoch = epoch;
    g_autoptr(JSCValue) manual = jsc_value_object_get_property(message, "manual");
    request->manual = jsc_value_to_boolean(manual);
    if (eq(op, "save")) {
        request->candidate = field(message, "login");
        char *separator = strchr(request->candidate, '\n');
        if (!separator || !separator[1] || strlen(request->candidate) > 16384) {
            release(request);
            return TRUE;
        }
    } else {
        request->reply = webkit_script_message_reply_ref(reply);
        request->context = g_object_ref(jsc_value_get_context(message));
    }
    secret_password_lookup(&schema, NULL, looked_up, request, ATTRIBUTES(request->origin));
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

static void invoke(Tab *tab, const char *code) {
    webkit_web_view_evaluate_javascript(tab->view, code, -1, PASSWORD_WORLD, NULL, NULL, NULL, NULL);
}

void passwords_resume(void) {
    epoch++;
    if (browser.private_mode) return;
    for (GList *node = browser.windows; node; node = node->next) {
        Window *w = node->data;
        for (int i = 0; i < gtk_notebook_get_n_pages(GTK_NOTEBOOK(w->book)); i++) {
            GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(w->book), i);
            invoke(g_object_get_data(G_OBJECT(page), "tab"), "globalThis.loginAction?.('clear')");
        }
    }
}

void password_command(const char *cmd) {
    Tab *tab = current_tab();
    g_autofree char *origin = site(tab);
    if (browser.private_mode) return notice("Passwords disabled in private mode");
    if (!origin) return notice("Saved logins require HTTPS or loopback");
    if (eq(cmd, "password-forget")) {
        if (confirm("Forget", origin))
            secret_password_clear(&schema, NULL, forgotten, NULL, ATTRIBUTES(origin));
        return;
    }
    if (!enabled("content.passwords")) return notice("Password saving disabled");
    if (!browser.paused) handoff();
    invoke(tab, eq(cmd, "password-save") ? "globalThis.loginAction?.('save')"
                                         : "globalThis.loginAction?.('fill')");
}
