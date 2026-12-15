/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "nautilus-disk-usage-scanner.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>

/* Smaller ones than these are too small to be seen in the view. */
#define MAX_CHILDREN 100

typedef struct
{
    GPtrArray *paths;
    char *directory_path;
    GPtrArray *known_paths;
    NautilusDiskUsageCallback node_callback;
    gpointer user_data;

    /* Only used by the thread */
    GHashTable *seen_hard_links;
} ScanData;

typedef struct
{
    dev_t device;
    ino_t inode;
} FileId;

typedef struct
{
    GTask *task;
    char *path;
    NautilusDiskUsageNode *node;
} Delivery;

static guint
file_id_hash (gconstpointer key)
{
    const FileId *id = key;
    gint64 inode = id->inode;

    return g_int64_hash (&inode) ^ (guint) id->device;
}

static gboolean
file_id_equal (gconstpointer a,
               gconstpointer b)
{
    const FileId *id_a = a;
    const FileId *id_b = b;

    return id_a->inode == id_b->inode && id_a->device == id_b->device;
}

static void
scan_data_free (ScanData *data)
{
    g_ptr_array_unref (data->paths);
    g_free (data->directory_path);
    g_clear_pointer (&data->known_paths, g_ptr_array_unref);
    g_hash_table_unref (data->seen_hard_links);
    g_free (data);
}

NautilusDiskUsageNode *
nautilus_disk_usage_node_new (const char                *name,
                              guint64                    size,
                              NautilusDiskUsageCategory  category)
{
    NautilusDiskUsageNode *node = g_new0 (NautilusDiskUsageNode, 1);

    node->name = g_filename_display_name (name);
    node->size = size;
    node->category = category;

    return node;
}

void
nautilus_disk_usage_node_free (NautilusDiskUsageNode *node)
{
    g_free (node->name);
    g_clear_pointer (&node->children, g_ptr_array_unref);
    g_free (node);
}

/* Only looks at the name, because opening each file would be too slow. */
NautilusDiskUsageCategory
nautilus_disk_usage_get_category (const char *file_name)
{
    static const char * const archive_types[] =
    {
        "application/zip", "application/x-tar", "application/gzip", "application/x-7z-compressed",
        "application/x-xz", "application/x-bzip", "application/x-bzip2", "application/zstd",
        "application/vnd.rar", "application/x-rar", "application/x-lzma",
        "application/vnd.debian.binary-package", "application/x-deb", "application/x-rpm",
        "application/x-cd-image", "application/vnd.efi.iso", "application/x-raw-disk-image",
        "application/vnd.efi.img", "application/vnd.appimage", "application/java-archive",
        "application/x-java-archive", "application/vnd.android.package-archive", "application/vnd.squashfs",
        NULL
    };
    static const char * const document_types[] =
    {
        "application/pdf", "application/postscript", "application/rtf", "application/msword",
        "application/epub+zip", "application/vnd.ms-excel", "application/vnd.ms-powerpoint",
        "application/x-mobipocket-ebook",
        NULL
    };
    g_autofree char *type = g_content_type_guess (file_name, NULL, 0, NULL);

    if (g_str_has_prefix (type, "image/") ||
        g_str_has_prefix (type, "video/") ||
        g_str_has_prefix (type, "audio/"))
    {
        return NAUTILUS_DISK_USAGE_MEDIA;
    }

    if (g_strv_contains (archive_types, type) ||
        strstr (type, "compressed-tar") != NULL)
    {
        return NAUTILUS_DISK_USAGE_ARCHIVE;
    }

    if (g_str_has_prefix (type, "text/") ||
        g_strv_contains (document_types, type) ||
        strstr (type, "opendocument") != NULL ||
        strstr (type, "officedocument") != NULL ||
        g_content_type_is_a (type, "text/plain"))
    {
        return NAUTILUS_DISK_USAGE_DOCUMENT;
    }

    return NAUTILUS_DISK_USAGE_OTHER;
}

/* The space taken by the file itself, or 0 if it was already counted through
 * another hard link. */
static guint64
get_own_size (ScanData          *data,
              const struct stat *info)
{
    if (info->st_nlink > 1 && !S_ISDIR (info->st_mode))
    {
        FileId *id = g_new (FileId, 1);

        id->device = info->st_dev;
        id->inode = info->st_ino;
        if (!g_hash_table_add (data->seen_hard_links, id))
        {
            return 0;
        }
    }

    return (guint64) info->st_blocks * 512;
}

static int
compare_nodes (gconstpointer a,
               gconstpointer b)
{
    const NautilusDiskUsageNode *node_a = *(NautilusDiskUsageNode * const *) a;
    const NautilusDiskUsageNode *node_b = *(NautilusDiskUsageNode * const *) b;

    return (node_a->size < node_b->size) - (node_a->size > node_b->size);
}

static void
finish_children (NautilusDiskUsageNode *node)
{
    g_ptr_array_sort (node->children, compare_nodes);
    if (node->children->len > MAX_CHILDREN)
    {
        g_ptr_array_set_size (node->children, MAX_CHILDREN);
    }
}

/* Adds up everything inside of the folder, including its subfolders.
 *
 * @node: the totals are added here
 * @children: (nullable): to also get a node for each direct child */
static void
scan_folder (ScanData              *data,
             const char            *path,
             dev_t                  device,
             NautilusDiskUsageNode *node,
             GPtrArray             *children,
             GCancellable          *cancellable)
{
    g_autoptr (GPtrArray) subfolders = g_ptr_array_new_with_free_func (g_free);
    DIR *dir = opendir (path);
    struct dirent *entry;

    if (dir == NULL)
    {
        node->is_incomplete = TRUE;
        return;
    }

    while (!g_cancellable_is_cancelled (cancellable) && (entry = readdir (dir)) != NULL)
    {
        struct stat info;
        guint64 size;

        if (strcmp (entry->d_name, ".") == 0 || strcmp (entry->d_name, "..") == 0)
        {
            continue;
        }

        if (fstatat (dirfd (dir), entry->d_name, &info, AT_SYMLINK_NOFOLLOW) != 0)
        {
            if (errno != ENOENT)
            {
                node->is_incomplete = TRUE;
            }
            continue;
        }

        if (info.st_dev != device)
        {
            /* Another file system is mounted here. */
            continue;
        }

        if (S_ISDIR (info.st_mode))
        {
            /* Visit them after closing this folder, to not run out of file
             * descriptors in deep hierarchies. */
            g_ptr_array_add (subfolders, g_strdup (entry->d_name));
        }

        size = get_own_size (data, &info);
        node->size += size;
        if (children != NULL && !S_ISDIR (info.st_mode))
        {
            g_ptr_array_add (children,
                             nautilus_disk_usage_node_new (entry->d_name, size,
                                                           nautilus_disk_usage_get_category (entry->d_name)));
        }
    }
    closedir (dir);

    for (guint i = 0; i < subfolders->len && !g_cancellable_is_cancelled (cancellable); i++)
    {
        const char *name = g_ptr_array_index (subfolders, i);
        g_autofree char *subfolder_path = g_build_filename (path, name, NULL);
        guint64 previous_size = node->size;
        gboolean previous_incomplete = node->is_incomplete;

        node->is_incomplete = FALSE;
        scan_folder (data, subfolder_path, device, node, NULL, cancellable);

        if (children != NULL)
        {
            NautilusDiskUsageNode *child_node =
                nautilus_disk_usage_node_new (name, node->size - previous_size, NAUTILUS_DISK_USAGE_FOLDER);

            child_node->is_incomplete = node->is_incomplete;
            g_ptr_array_add (children, child_node);
        }
        node->is_incomplete |= previous_incomplete;
    }
}

static NautilusDiskUsageNode *
scan_path (ScanData     *data,
           const char   *path,
           GCancellable *cancellable)
{
    g_autofree char *name = g_path_get_basename (path);
    g_autofree char *parent_path = g_path_get_dirname (path);
    NautilusDiskUsageNode *node;
    struct stat info;
    struct stat parent_info;

    if (lstat (path, &info) != 0)
    {
        node = nautilus_disk_usage_node_new (name, 0, NAUTILUS_DISK_USAGE_OTHER);
        node->is_incomplete = (errno != ENOENT);

        return node;
    }

    if (!S_ISDIR (info.st_mode))
    {
        return nautilus_disk_usage_node_new (name, get_own_size (data, &info),
                                             nautilus_disk_usage_get_category (name));
    }

    node = nautilus_disk_usage_node_new (name, 0, NAUTILUS_DISK_USAGE_FOLDER);
    if (stat (parent_path, &parent_info) == 0 && parent_info.st_dev != info.st_dev)
    {
        /* Another file system is mounted here. */
        return node;
    }

    node->size = get_own_size (data, &info);
    node->children = g_ptr_array_new_with_free_func ((GDestroyNotify) nautilus_disk_usage_node_free);
    scan_folder (data, path, info.st_dev, node, node->children, cancellable);
    finish_children (node);

    return node;
}

/* Measures the files which are in the directory, but not in the known ones. */
static NautilusDiskUsageNode *
scan_others (ScanData     *data,
             GCancellable *cancellable)
{
    g_autoptr (GHashTable) known_paths = g_hash_table_new (g_str_hash, g_str_equal);
    g_autoptr (GDir) dir = g_dir_open (data->directory_path, 0, NULL);
    NautilusDiskUsageNode *node = nautilus_disk_usage_node_new ("", 0, NAUTILUS_DISK_USAGE_FOLDER);
    const char *name;

    node->children = g_ptr_array_new_with_free_func ((GDestroyNotify) nautilus_disk_usage_node_free);

    if (dir == NULL)
    {
        node->is_incomplete = TRUE;
        return node;
    }

    for (guint i = 0; i < data->known_paths->len; i++)
    {
        g_hash_table_add (known_paths, g_ptr_array_index (data->known_paths, i));
    }

    while (!g_cancellable_is_cancelled (cancellable) && (name = g_dir_read_name (dir)) != NULL)
    {
        g_autofree char *path = g_build_filename (data->directory_path, name, NULL);
        NautilusDiskUsageNode *child;

        if (g_hash_table_contains (known_paths, path))
        {
            continue;
        }

        child = scan_path (data, path, cancellable);
        node->size += child->size;
        node->is_incomplete |= child->is_incomplete;
        /* Only one level is shown. */
        g_clear_pointer (&child->children, g_ptr_array_unref);
        g_ptr_array_add (node->children, child);
    }
    finish_children (node);

    return node;
}

static gboolean
deliver (gpointer user_data)
{
    Delivery *delivery = user_data;
    ScanData *data = g_task_get_task_data (delivery->task);

    /* The user data may be gone if cancelled. */
    if (!g_cancellable_is_cancelled (g_task_get_cancellable (delivery->task)))
    {
        data->node_callback (delivery->path, g_steal_pointer (&delivery->node), data->user_data);
    }

    return G_SOURCE_REMOVE;
}

static void
delivery_free (gpointer user_data)
{
    Delivery *delivery = user_data;

    g_clear_pointer (&delivery->node, nautilus_disk_usage_node_free);
    g_free (delivery->path);
    g_object_unref (delivery->task);
    g_free (delivery);
}

static void
schedule_delivery (GTask                 *task,
                   const char            *path,
                   NautilusDiskUsageNode *node)
{
    Delivery *delivery = g_new0 (Delivery, 1);

    delivery->task = g_object_ref (task);
    delivery->path = g_strdup (path);
    delivery->node = node;

    /* Same priority as the completion of the task, so it comes after these. */
    g_main_context_invoke_full (g_task_get_context (task), G_PRIORITY_DEFAULT,
                                deliver, delivery, delivery_free);
}

static void
scan_thread (GTask        *task,
             gpointer      source_object,
             gpointer      task_data,
             GCancellable *cancellable)
{
    ScanData *data = task_data;

    for (guint i = 0; i < data->paths->len && !g_cancellable_is_cancelled (cancellable); i++)
    {
        const char *path = g_ptr_array_index (data->paths, i);

        schedule_delivery (task, path, scan_path (data, path, cancellable));
    }

    if (data->directory_path != NULL && !g_cancellable_is_cancelled (cancellable))
    {
        schedule_delivery (task, NULL, scan_others (data, cancellable));
    }

    g_task_return_boolean (task, TRUE);
}

/**
 * nautilus_disk_usage_scan_async:
 * @paths: (transfer none) (element-type filename): the files to measure
 * @directory_path: (nullable): measure also what is in this directory without
 *   being in @known_paths, e.g. hidden files
 * @known_paths: (nullable): required if @directory_path is given
 * @node_callback: called for each result, in the thread-default main context,
 *   unless @cancellable is cancelled
 *
 * Measures how much disk space is taken by each of the files. Folders include
 * all their contents, except for other file systems mounted inside of them.
 */
void
nautilus_disk_usage_scan_async (GPtrArray                 *paths,
                                const char                *directory_path,
                                GPtrArray                 *known_paths,
                                GCancellable              *cancellable,
                                NautilusDiskUsageCallback  node_callback,
                                GAsyncReadyCallback        callback,
                                gpointer                   user_data)
{
    g_autoptr (GTask) task = g_task_new (NULL, cancellable, callback, user_data);
    ScanData *data = g_new0 (ScanData, 1);

    data->paths = g_ptr_array_ref (paths);
    data->directory_path = g_strdup (directory_path);
    data->known_paths = known_paths != NULL ? g_ptr_array_ref (known_paths) : NULL;
    data->node_callback = node_callback;
    data->user_data = user_data;
    data->seen_hard_links = g_hash_table_new_full (file_id_hash, file_id_equal, g_free, NULL);

    g_task_set_task_data (task, data, (GDestroyNotify) scan_data_free);
    g_task_run_in_thread (task, scan_thread);
}

gboolean
nautilus_disk_usage_scan_finish (GAsyncResult  *result,
                                 GError       **error)
{
    return g_task_propagate_boolean (G_TASK (result), error);
}
