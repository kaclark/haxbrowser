// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#import <WebKit/WebKit.h>
void content_attach(WKUserContentController *manager);
void content_reload(BOOL fetch);
