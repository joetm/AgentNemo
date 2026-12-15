/*
 * Copyright (C) 2026 The AgentNemo Developers
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Hidden AgentNemo settings in a hand-editable key file.
 */

#include <config.h>
#include <errno.h>
#include <gio/gio.h>

#include "nautilus-agentnemo-config.h"
#include "nautilus-directory-private.h"

#define CONFIG_FILE_NAME "agentnemo.conf"
#define GROUP_THUMBNAILS "Thumbnails"
#define KEY_MAX_FILES    "max-files-per-folder"

static const char default_contents[] =
    "# AgentNemo settings that are not shown in the Preferences window.\n"
    "# Changes take effect as soon as this file is saved; no restart needed.\n"
    "# Delete this file to get the defaults back.\n"
    "\n"
    "[" GROUP_THUMBNAILS "]\n"
    "# Folders containing more files than this show plain icons, and no\n"
    "# thumbnails are generated for them. This keeps very large folders\n"
    "# fast and avoids long thumbnailing runs. 0 = no limit.\n"
    KEY_MAX_FILES "=" G_STRINGIFY (AGENTNEMO_DEFAULT_THUMBNAIL_MAX_FILES) "\n";

static gboolean loaded = FALSE;
static guint thumbnail_max_files = AGENTNEMO_DEFAULT_THUMBNAIL_MAX_FILES;
static GFileMonitor *monitor = NULL;

static char *
get_config_path (void)
{
    return g_build_filename (g_get_user_config_dir (), EXECUTABLE_NAME, CONFIG_FILE_NAME, NULL);
}

/* Returns TRUE if a value changed. */
static gboolean
load (void)
{
    g_autofree char *path = get_config_path ();
    g_autoptr (GKeyFile) key_file = g_key_file_new ();
    g_autoptr (GError) error = NULL;
    guint new_max_files = AGENTNEMO_DEFAULT_THUMBNAIL_MAX_FILES;
    gboolean changed;

    if (g_key_file_load_from_file (key_file, path, G_KEY_FILE_NONE, &error))
    {
        gint64 value = g_key_file_get_int64 (key_file, GROUP_THUMBNAILS, KEY_MAX_FILES, &error);

        if (error == NULL && value >= 0 && value <= G_MAXUINT)
        {
            new_max_files = (guint) value;
        }
        else if (!g_error_matches (error, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_KEY_NOT_FOUND) &&
                 !g_error_matches (error, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_GROUP_NOT_FOUND))
        {
            g_warning ("%s: invalid value for [%s] %s, using the default (%d)",
                       path, GROUP_THUMBNAILS, KEY_MAX_FILES,
                       AGENTNEMO_DEFAULT_THUMBNAIL_MAX_FILES);
        }
    }
    else if (!g_error_matches (error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
    {
        g_warning ("Could not read %s: %s", path, error->message);
    }

    changed = (new_max_files != thumbnail_max_files);
    thumbnail_max_files = new_max_files;
    loaded = TRUE;

    return changed;
}

static void
write_defaults_if_missing (void)
{
    g_autofree char *path = get_config_path ();
    g_autofree char *dir = g_path_get_dirname (path);
    g_autoptr (GError) error = NULL;

    if (g_file_test (path, G_FILE_TEST_EXISTS))
    {
        return;
    }

    if (g_mkdir_with_parents (dir, 0700) != 0 ||
        !g_file_set_contents (path, default_contents, -1, &error))
    {
        g_warning ("Could not create %s: %s", path,
                   error != NULL ? error->message : g_strerror (errno));
    }
}

static void
on_config_file_changed (GFileMonitor      *file_monitor,
                        GFile             *file,
                        GFile             *other_file,
                        GFileMonitorEvent  event_type,
                        gpointer           user_data)
{
    if (event_type == G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED ||
        event_type == G_FILE_MONITOR_EVENT_CHANGED)
    {
        /* Wait for CHANGES_DONE_HINT instead of reading half-written files. */
        return;
    }

    if (load ())
    {
        /* Re-evaluate thumbnails for everything on screen. */
        emit_change_signals_for_all_files_in_all_directories ();
    }
}

void
nautilus_agentnemo_config_init (void)
{
    g_autofree char *path = NULL;
    g_autoptr (GFile) file = NULL;

    if (monitor != NULL)
    {
        return;
    }

    write_defaults_if_missing ();
    load ();

    path = get_config_path ();
    file = g_file_new_for_path (path);
    monitor = g_file_monitor_file (file, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
    if (monitor != NULL)
    {
        g_signal_connect (monitor, "changed", G_CALLBACK (on_config_file_changed), NULL);
    }
}

guint
nautilus_agentnemo_config_get_thumbnail_max_files (void)
{
    if (G_UNLIKELY (!loaded))
    {
        load ();
    }

    return thumbnail_max_files;
}
