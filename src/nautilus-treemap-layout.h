/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <glib.h>
#include <graphene.h>

G_BEGIN_DECLS

void nautilus_treemap_layout (const double          *sizes,
                              guint                  n_sizes,
                              const graphene_rect_t *area,
                              graphene_rect_t       *rects);

G_END_DECLS
