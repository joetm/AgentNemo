/*
 * Copyright (C) 2026 The AgentNemo Developers
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <gtk/gtk.h>

G_BEGIN_DECLS

#define NAUTILUS_TYPE_DISK_SPACE_PANEL (nautilus_disk_space_panel_get_type ())

G_DECLARE_FINAL_TYPE (NautilusDiskSpacePanel, nautilus_disk_space_panel,
                      NAUTILUS, DISK_SPACE_PANEL, GtkWidget)

void nautilus_disk_space_panel_set_location (NautilusDiskSpacePanel *self,
                                             GFile                  *location);

G_END_DECLS
