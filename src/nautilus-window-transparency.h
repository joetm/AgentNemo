/*
 * Copyright (C) 2026 The AgentNemo Developers
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* Experimental: translucent backgrounds for the main windows. Everything for
 * this feature lives in nautilus-window-transparency.c, the two
 * "transparent-background"/"background-opacity" keys in the gschema, and the
 * "Appearance" group in the preferences UI, so it can be removed cleanly. */

void nautilus_window_transparency_init               (void);
void nautilus_window_transparency_bind_preferences   (GtkBuilder *builder);

G_END_DECLS
