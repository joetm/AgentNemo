/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

typedef enum
{
    NAUTILUS_DISK_USAGE_FOLDER,
    NAUTILUS_DISK_USAGE_MEDIA,
    NAUTILUS_DISK_USAGE_ARCHIVE,
    NAUTILUS_DISK_USAGE_DOCUMENT,
    NAUTILUS_DISK_USAGE_OTHER,
} NautilusDiskUsageCategory;

typedef struct
{
    char *name;
    guint64 size;
    NautilusDiskUsageCategory category;
    /* Some of the contents could not be read. */
    gboolean is_incomplete;
    /* (nullable): what is directly inside of a folder, largest first. The
     * smallest ones may be missing. */
    GPtrArray *children;
} NautilusDiskUsageNode;

/**
 * NautilusDiskUsageCallback:
 * @path: (nullable): the path which was measured. If %NULL, the node is for all
 *   the files in the directory which were not in the list of known paths.
 * @node: (transfer full): the result
 * @user_data: user data
 */
typedef void (*NautilusDiskUsageCallback) (const char            *path,
                                           NautilusDiskUsageNode *node,
                                           gpointer               user_data);

NautilusDiskUsageNode     *nautilus_disk_usage_node_new            (const char                *name,
                                                                    guint64                    size,
                                                                    NautilusDiskUsageCategory  category);
void                       nautilus_disk_usage_node_free           (NautilusDiskUsageNode     *node);
NautilusDiskUsageCategory  nautilus_disk_usage_get_category        (const char                *file_name);

void                       nautilus_disk_usage_scan_async          (GPtrArray                 *paths,
                                                                    const char                *directory_path,
                                                                    GPtrArray                 *known_paths,
                                                                    GCancellable              *cancellable,
                                                                    NautilusDiskUsageCallback  node_callback,
                                                                    GAsyncReadyCallback        callback,
                                                                    gpointer                   user_data);
gboolean                   nautilus_disk_usage_scan_finish         (GAsyncResult              *result,
                                                                    GError                   **error);

G_DEFINE_AUTOPTR_CLEANUP_FUNC (NautilusDiskUsageNode, nautilus_disk_usage_node_free)

G_END_DECLS
