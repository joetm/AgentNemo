/*
 * Copyright (C) 2026 The AgentNemo Developers
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Sidebar panel showing the free space of the filesystem that holds the
 * current location. It refreshes when the location changes, periodically
 * while the panel is visible, and when the window becomes active again.
 *
 * It is also a toggle button, which shows what takes up the space in the
 * current folder (see nautilus-disk-usage-view.c).
 */

#include <config.h>
#include <glib/gi18n.h>

#include "nautilus-disk-space-panel.h"

/* How often to re-read the free space while the panel is on screen. A
 * filesystem query is a single statfs() for local disks, so this is cheap. */
#define REFRESH_INTERVAL_SECONDS 3

/* Below this fraction of free space the panel is styled as a warning. */
#define LOW_SPACE_FRACTION 0.10

struct _NautilusDiskSpacePanel
{
    GtkWidget parent_instance;

    GtkWidget *button;
    GtkWidget *box;
    GtkWidget *free_label;
    GtkWidget *level_bar;
    GtkWidget *total_label;

    GFile *location;       /* what the user is viewing */
    GFile *queried_file;   /* what we actually query (may fall back to home) */
    GCancellable *cancellable;
    guint refresh_id;
    gulong active_handler_id;
    GtkWindow *window;
};

G_DEFINE_FINAL_TYPE (NautilusDiskSpacePanel, nautilus_disk_space_panel, GTK_TYPE_WIDGET)

static void query_filesystem (NautilusDiskSpacePanel *self,
                              GFile                  *file);

static void
show_unknown (NautilusDiskSpacePanel *self)
{
    gtk_label_set_text (GTK_LABEL (self->free_label), _("Free space unknown"));
    gtk_label_set_text (GTK_LABEL (self->total_label), "");
    gtk_level_bar_set_value (GTK_LEVEL_BAR (self->level_bar), 0.0);
    gtk_widget_remove_css_class (self->box, "low-space");
    gtk_widget_set_tooltip_text (GTK_WIDGET (self), _("Show or hide the disk usage of this folder"));
}

static void
show_info (NautilusDiskSpacePanel *self,
           guint64                 free_bytes,
           guint64                 total_bytes,
           const char             *fs_type)
{
    g_autofree char *free_str = g_format_size (free_bytes);
    g_autofree char *total_str = g_format_size (total_bytes);
    g_autofree char *used_str = g_format_size (total_bytes - MIN (free_bytes, total_bytes));
    g_autofree char *free_text = NULL;
    g_autofree char *total_text = NULL;
    g_autofree char *path = NULL;
    g_autofree char *tooltip = NULL;
    g_autofree char *disk_info = NULL;
    gdouble free_fraction = (gdouble) free_bytes / (gdouble) total_bytes;

    /* Translators: %s is a size, e.g. "120.5 GB free" */
    free_text = g_strdup_printf (_("%s free"), free_str);
    /* Translators: 1st %s is the used size, 2nd the disk size,
     * e.g. "391.6 GB used of 512.1 GB" */
    total_text = g_strdup_printf (_("%s used of %s"), used_str, total_str);

    gtk_label_set_text (GTK_LABEL (self->free_label), free_text);
    gtk_label_set_text (GTK_LABEL (self->total_label), total_text);
    gtk_level_bar_set_value (GTK_LEVEL_BAR (self->level_bar),
                             CLAMP (1.0 - free_fraction, 0.0, 1.0));

    if (free_fraction < LOW_SPACE_FRACTION)
    {
        gtk_widget_add_css_class (self->box, "low-space");
    }
    else
    {
        gtk_widget_remove_css_class (self->box, "low-space");
    }

    path = g_file_get_parse_name (self->queried_file);
    /* Translators: tooltip of the disk space panel. 1st %s is a folder path,
     * 2nd/3rd are sizes, 4th is a percentage-free number. */
    disk_info = g_strdup_printf (_("Disk containing %s\n%s used, %s free (%.0f%% free)%s%s"),
                                 path, used_str, free_str, free_fraction * 100.0,
                                 fs_type != NULL ? "\n" : "",
                                 fs_type != NULL ? fs_type : "");
    tooltip = g_strconcat (_("Show or hide the disk usage of this folder"), "\n\n", disk_info, NULL);
    gtk_widget_set_tooltip_text (GTK_WIDGET (self), tooltip);
}

static void
on_query_done (GObject      *source,
               GAsyncResult *result,
               gpointer      user_data)
{
    GFile *file = G_FILE (source);
    g_autoptr (GFileInfo) info = NULL;
    g_autoptr (GError) error = NULL;
    NautilusDiskSpacePanel *self;
    guint64 free_bytes;
    guint64 total_bytes;

    info = g_file_query_filesystem_info_finish (file, result, &error);
    if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
        return;
    }

    self = NAUTILUS_DISK_SPACE_PANEL (user_data);

    if (info == NULL ||
        !g_file_info_has_attribute (info, G_FILE_ATTRIBUTE_FILESYSTEM_FREE) ||
        !g_file_info_has_attribute (info, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE) ||
        g_file_info_get_attribute_uint64 (info, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE) == 0)
    {
        g_autoptr (GFile) home = g_file_new_for_path (g_get_home_dir ());

        /* Virtual locations (Trash, Recent, Starred, search, Other Locations)
         * and some remote mounts have no meaningful free space; show the
         * home disk instead. */
        if (!g_file_equal (file, home))
        {
            query_filesystem (self, home);
        }
        else
        {
            show_unknown (self);
        }
        return;
    }

    free_bytes = g_file_info_get_attribute_uint64 (info, G_FILE_ATTRIBUTE_FILESYSTEM_FREE);
    total_bytes = g_file_info_get_attribute_uint64 (info, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE);

    show_info (self, free_bytes, total_bytes,
               g_file_info_get_attribute_string (info, G_FILE_ATTRIBUTE_FILESYSTEM_TYPE));
}

static void
query_filesystem (NautilusDiskSpacePanel *self,
                  GFile                  *file)
{
    g_set_object (&self->queried_file, file);

    g_file_query_filesystem_info_async (file,
                                        G_FILE_ATTRIBUTE_FILESYSTEM_FREE ","
                                        G_FILE_ATTRIBUTE_FILESYSTEM_SIZE ","
                                        G_FILE_ATTRIBUTE_FILESYSTEM_TYPE,
                                        G_PRIORITY_LOW,
                                        self->cancellable,
                                        on_query_done,
                                        self);
}

static void
refresh (NautilusDiskSpacePanel *self)
{
    g_autoptr (GFile) home = NULL;

    /* Drop any query still in flight so results can't arrive out of order. */
    g_cancellable_cancel (self->cancellable);
    g_clear_object (&self->cancellable);
    self->cancellable = g_cancellable_new ();

    if (self->location != NULL)
    {
        query_filesystem (self, self->location);
    }
    else
    {
        home = g_file_new_for_path (g_get_home_dir ());
        query_filesystem (self, home);
    }
}

static gboolean
on_refresh_timeout (gpointer user_data)
{
    NautilusDiskSpacePanel *self = NAUTILUS_DISK_SPACE_PANEL (user_data);

    /* Don't poll while the window is in the background; it refreshes as
     * soon as the window becomes active again. */
    if (self->window == NULL || gtk_window_is_active (self->window))
    {
        refresh (self);
    }

    return G_SOURCE_CONTINUE;
}

static void
on_window_active_changed (GtkWindow              *window,
                          GParamSpec             *pspec,
                          NautilusDiskSpacePanel *self)
{
    if (gtk_window_is_active (window))
    {
        refresh (self);
    }
}

static void
nautilus_disk_space_panel_map (GtkWidget *widget)
{
    NautilusDiskSpacePanel *self = NAUTILUS_DISK_SPACE_PANEL (widget);
    GtkRoot *root;

    GTK_WIDGET_CLASS (nautilus_disk_space_panel_parent_class)->map (widget);

    root = gtk_widget_get_root (widget);
    if (GTK_IS_WINDOW (root))
    {
        self->window = GTK_WINDOW (root);
        self->active_handler_id = g_signal_connect (root, "notify::is-active",
                                                    G_CALLBACK (on_window_active_changed),
                                                    self);
    }

    refresh (self);
    self->refresh_id = g_timeout_add_seconds (REFRESH_INTERVAL_SECONDS,
                                              on_refresh_timeout, self);
}

static void
nautilus_disk_space_panel_unmap (GtkWidget *widget)
{
    NautilusDiskSpacePanel *self = NAUTILUS_DISK_SPACE_PANEL (widget);

    g_clear_handle_id (&self->refresh_id, g_source_remove);
    if (self->window != NULL)
    {
        g_clear_signal_handler (&self->active_handler_id, self->window);
        self->window = NULL;
    }
    g_cancellable_cancel (self->cancellable);

    GTK_WIDGET_CLASS (nautilus_disk_space_panel_parent_class)->unmap (widget);
}

void
nautilus_disk_space_panel_set_location (NautilusDiskSpacePanel *self,
                                        GFile                  *location)
{
    g_return_if_fail (NAUTILUS_IS_DISK_SPACE_PANEL (self));

    if (location != NULL && self->location != NULL && g_file_equal (location, self->location))
    {
        return;
    }

    g_set_object (&self->location, location);

    if (gtk_widget_get_mapped (GTK_WIDGET (self)))
    {
        refresh (self);
    }
}

static void
nautilus_disk_space_panel_dispose (GObject *object)
{
    NautilusDiskSpacePanel *self = NAUTILUS_DISK_SPACE_PANEL (object);

    g_clear_handle_id (&self->refresh_id, g_source_remove);
    g_cancellable_cancel (self->cancellable);
    g_clear_object (&self->cancellable);
    g_clear_pointer (&self->button, gtk_widget_unparent);

    G_OBJECT_CLASS (nautilus_disk_space_panel_parent_class)->dispose (object);
}

static void
nautilus_disk_space_panel_finalize (GObject *object)
{
    NautilusDiskSpacePanel *self = NAUTILUS_DISK_SPACE_PANEL (object);

    g_clear_object (&self->location);
    g_clear_object (&self->queried_file);

    G_OBJECT_CLASS (nautilus_disk_space_panel_parent_class)->finalize (object);
}

static void
nautilus_disk_space_panel_init (NautilusDiskSpacePanel *self)
{
    GtkWidget *icon;
    GtkWidget *row;

    self->cancellable = g_cancellable_new ();

    self->box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class (self->box, "disk-space-panel");

    /* The action keeps the button pressed for as long as the active tab shows
     * the disk usage, and insensitive where there are no files. */
    self->button = gtk_toggle_button_new ();
    gtk_button_set_child (GTK_BUTTON (self->button), self->box);
    gtk_widget_add_css_class (self->button, "flat");
    /* Leave the keyboard focus in the view. */
    gtk_widget_set_focus_on_click (self->button, FALSE);
    gtk_actionable_set_action_name (GTK_ACTIONABLE (self->button), "slot.disk-usage");
    gtk_widget_set_parent (self->button, GTK_WIDGET (self));

    row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_box_append (GTK_BOX (self->box), row);

    icon = gtk_image_new_from_icon_name ("drive-harddisk-symbolic");
    gtk_widget_set_valign (icon, GTK_ALIGN_CENTER);
    gtk_box_append (GTK_BOX (row), icon);

    self->free_label = gtk_label_new (NULL);
    gtk_label_set_xalign (GTK_LABEL (self->free_label), 0.0);
    gtk_label_set_ellipsize (GTK_LABEL (self->free_label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand (self->free_label, TRUE);
    gtk_widget_add_css_class (self->free_label, "heading");
    gtk_box_append (GTK_BOX (row), self->free_label);

    /* Shows how full the disk is. Default offsets are removed so the bar
     * uses the accent color; low space is signalled via the low-space class. */
    self->level_bar = gtk_level_bar_new_for_interval (0.0, 1.0);
    gtk_level_bar_remove_offset_value (GTK_LEVEL_BAR (self->level_bar), GTK_LEVEL_BAR_OFFSET_LOW);
    gtk_level_bar_remove_offset_value (GTK_LEVEL_BAR (self->level_bar), GTK_LEVEL_BAR_OFFSET_HIGH);
    gtk_level_bar_remove_offset_value (GTK_LEVEL_BAR (self->level_bar), GTK_LEVEL_BAR_OFFSET_FULL);
    gtk_box_append (GTK_BOX (self->box), self->level_bar);

    self->total_label = gtk_label_new (NULL);
    gtk_label_set_xalign (GTK_LABEL (self->total_label), 0.0);
    gtk_label_set_ellipsize (GTK_LABEL (self->total_label), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class (self->total_label, "caption");
    gtk_widget_add_css_class (self->total_label, "dim-label");
    gtk_box_append (GTK_BOX (self->box), self->total_label);

    show_unknown (self);
}

static void
nautilus_disk_space_panel_class_init (NautilusDiskSpacePanelClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

    object_class->dispose = nautilus_disk_space_panel_dispose;
    object_class->finalize = nautilus_disk_space_panel_finalize;
    widget_class->map = nautilus_disk_space_panel_map;
    widget_class->unmap = nautilus_disk_space_panel_unmap;

    gtk_widget_class_set_layout_manager_type (widget_class, GTK_TYPE_BIN_LAYOUT);
    gtk_widget_class_set_css_name (widget_class, "disk-space-panel");
}
