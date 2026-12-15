/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "nautilus-sorted-list-base.h"

G_BEGIN_DECLS

#define NAUTILUS_TYPE_DISK_USAGE_VIEW (nautilus_disk_usage_view_get_type())

G_DECLARE_FINAL_TYPE (NautilusDiskUsageView, nautilus_disk_usage_view, NAUTILUS, DISK_USAGE_VIEW, NautilusSortedListBase)

NautilusDiskUsageView *nautilus_disk_usage_view_new (void);

G_END_DECLS
