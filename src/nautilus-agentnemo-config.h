/*
 * Copyright (C) 2026 The AgentNemo Developers
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <glib.h>

G_BEGIN_DECLS

/* Hidden settings that are not shown in the Preferences window, read from a
 * plain-text file: ~/.config/agentnemo/agentnemo.conf. The file is created
 * with defaults and comments on first start, and re-read whenever it changes. */

#define AGENTNEMO_DEFAULT_THUMBNAIL_MAX_FILES 1000

void  nautilus_agentnemo_config_init                    (void);

/* Folders with more files than this get no thumbnails. 0 means no limit. */
guint nautilus_agentnemo_config_get_thumbnail_max_files (void);

G_END_DECLS
