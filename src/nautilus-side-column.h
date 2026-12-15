/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <adwaita.h>

#include "nautilus-directory.h"
#include "nautilus-file.h"

G_BEGIN_DECLS

#define NAUTILUS_TYPE_SIDE_COLUMN (nautilus_side_column_get_type())

G_DECLARE_FINAL_TYPE (NautilusSideColumn, nautilus_side_column, NAUTILUS, SIDE_COLUMN, AdwBin)

NautilusSideColumn *nautilus_side_column_new             (NautilusDirectory  *directory,
                                                          GtkSorter          *sorter);
NautilusDirectory  *nautilus_side_column_get_directory   (NautilusSideColumn *self);
NautilusFile       *nautilus_side_column_get_first_file  (NautilusSideColumn *self);
void                nautilus_side_column_set_highlighted (NautilusSideColumn *self,
                                                          GFile              *location);
void                nautilus_side_column_set_icon_size   (NautilusSideColumn *self,
                                                          guint               icon_size);

G_END_DECLS
