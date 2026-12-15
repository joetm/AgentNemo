/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <adwaita.h>

G_BEGIN_DECLS

typedef enum
{
    NAUTILUS_TRANSITION_NONE,
    NAUTILUS_TRANSITION_CROSSFADE,
    /* The old contents grow from the origin, revealing the new ones. */
    NAUTILUS_TRANSITION_ZOOM_IN,
    NAUTILUS_TRANSITION_ZOOM_OUT,
    /* Only for the new contents */
    NAUTILUS_TRANSITION_SLIDE_IN,
} NautilusTransition;

#define NAUTILUS_TYPE_TRANSITION_BIN (nautilus_transition_bin_get_type())

G_DECLARE_FINAL_TYPE (NautilusTransitionBin, nautilus_transition_bin, NAUTILUS, TRANSITION_BIN, AdwBin)

gboolean               nautilus_transitions_enabled       (GtkWidget             *widget);

NautilusTransitionBin *nautilus_transition_bin_new        (void);
void                   nautilus_transition_bin_prepare    (NautilusTransitionBin *self,
                                                           NautilusTransition     transition);
void                   nautilus_transition_bin_set_origin (NautilusTransitionBin *self,
                                                           const graphene_rect_t *origin);
void                   nautilus_transition_bin_run        (NautilusTransitionBin *self);

G_END_DECLS
