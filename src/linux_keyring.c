// SPDX-License-Identifier: GPL-3.0-or-later
#include "passwords.h"
#include <libsecret/secret.h>

// Keyring labels and search attributes are public metadata. Both form values
// belong in the secret, separated by a newline (single-line HTML inputs).
static const SecretSchema schema = {
    .name = "org.haxbrowser.Login",
    .attributes = {{"profile", SECRET_SCHEMA_ATTRIBUTE_STRING}, {"origin", SECRET_SCHEMA_ATTRIBUTE_STRING}}
};
#define ATTRIBUTES(origin) "profile", browser.profile, "origin", (origin), NULL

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

typedef struct {
    LoginResult done;
    gpointer data;
} Lookup;

static void looked_up(GObject *source, GAsyncResult *result, gpointer data) {
    (void)source;
    g_autofree Lookup *lookup = data;
    g_autoptr(GError) error = NULL;
    char *stored = secret_password_lookup_nonpageable_finish(result, &error);
    lookup->done(stored, error != NULL, lookup->data);
    if (stored) secret_password_free(stored);
}

void login_lookup(const char *origin, LoginResult done, gpointer data) {
    Lookup *lookup = g_new(Lookup, 1);
    *lookup = (Lookup){done, data};
    secret_password_lookup(&schema, NULL, looked_up, lookup, ATTRIBUTES(origin));
}

void login_store(const char *origin, const char *candidate, gboolean update) {
    (void)update;
    g_autofree char *label = g_strdup_printf("Haxbrowser [%s] %s", browser.profile, origin);
    secret_password_store(&schema, SECRET_COLLECTION_DEFAULT, label, candidate, NULL, saved, NULL,
                          ATTRIBUTES(origin));
}

void login_forget(const char *origin) {
    secret_password_clear(&schema, NULL, forgotten, NULL, ATTRIBUTES(origin));
}
