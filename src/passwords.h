// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "platform.h"

#define PASSWORD_WORLD "hax.passwords"

// Only the top-frame login handler owns the reply. A null login means no fill.
typedef void (*PasswordReply)(gpointer data, const char *login);
void password_message(Tab *tab, const char *sender, const char *op, gboolean manual,
                      const char *candidate, PasswordReply reply, gpointer data);
void password_free(char *secret);
void password_command(const char *cmd);
void passwords_resume(void);

// Browser-specific operations. Return the canonical HTTPS or loopback origin.
char *password_site(Tab *tab);
gboolean password_confirm(const char *action, const char *origin);
void password_invoke(Tab *tab, const char *code);
void password_clear_views(void);

// Storage runs asynchronously. The result is borrowed for the callback's duration.
typedef void (*LoginResult)(const char *stored, gboolean failed, gpointer data);
void login_lookup(const char *origin, LoginResult done, gpointer data);
void login_store(const char *origin, const char *candidate, gboolean update);
void login_forget(const char *origin);
