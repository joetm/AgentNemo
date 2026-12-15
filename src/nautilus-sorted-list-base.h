/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "nautilus-list-base-private.h"

G_BEGIN_DECLS

/* Private header, to be included only by subclasses. */

#define NAUTILUS_TYPE_SORTED_LIST_BASE (nautilus_sorted_list_base_get_type())

G_DECLARE_DERIVABLE_TYPE (NautilusSortedListBase, nautilus_sorted_list_base, NAUTILUS, SORTED_LIST_BASE, NautilusListBase)

struct _NautilusSortedListBaseClass
{
    NautilusListBaseClass parent_class;

    /* Subclasses must set this. */
    guint view_id;

    /* Key in the preferences schema which stores the zoom level. Leave it as
     * NULL in views which cannot be zoomed. */
    const char *zoom_level_key;
};

/* Compares according to the current sort order of the view. */
int nautilus_sorted_list_base_compare_files (NautilusSortedListBase *self,
                                             NautilusFile           *file_a,
                                             NautilusFile           *file_b);

/* Creates a factory of name-and-icon cells which follow the zoom level. */
GtkListItemFactory *nautilus_sorted_list_base_create_name_factory (NautilusSortedListBase *self,
                                                                   int                     max_width_chars);

G_END_DECLS
