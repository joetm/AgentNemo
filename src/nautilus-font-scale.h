/*
 * Copyright (C) 2026 The AgentNemo Developers
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* App-wide text size, controlled from the "Text Size" row of the main menu
 * and stored in the "font-scale" setting. Everything for this feature lives in
 * nautilus-font-scale.c, the gschema key, and the menu row in
 * nautilus-window.ui. */

void nautilus_font_scale_init              (GtkApplication *app);
void nautilus_font_scale_bind_reset_button (GtkButton      *button);

G_END_DECLS
