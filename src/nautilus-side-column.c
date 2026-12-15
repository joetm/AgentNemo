/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "nautilus-side-column.h"

#include <glib/gi18n.h>

#include "nautilus-global-preferences.h"
#include "nautilus-list-base-private.h"

#ifdef GDK_WINDOWING_X11
#include <gdk/x11/gdkx.h>
#endif

/**
 * NautilusSideColumn:
 *
 * Lists the contents of a folder other than the one the view is at. Used by
 * NautilusColumnsView for the folders before and after the current one.
 *
 * It has no selection of its own, just a highlighted item. Clicking it is meant
 * to move the view to its folder, where all the file actions are available.
 */
struct _NautilusSideColumn
{
    AdwBin parent_instance;

    NautilusDirectory *directory;
    GListStore *store;
    GHashTable *files; /* Set of the files in the store. */
    GtkSingleSelection *selection;
    GtkListView *list_view;
    GtkWidget *empty_label;

    GFile *highlighted;
    guint icon_size;

    /* Drag and drop */
    NautilusFile *drop_file;
    GtkWidget *drop_row;
};

G_DEFINE_FINAL_TYPE (NautilusSideColumn, nautilus_side_column, ADW_TYPE_BIN)

enum
{
    PRESSED,
    PERFORM_DROP,
    LAST_SIGNAL
};

static guint signals[LAST_SIGNAL];

typedef struct
{
    GtkWidget *icon;
    GtkWidget *label;
    GtkWidget *arrow;
    NautilusFile *file;
    gulong changed_id;
} Row;

static void
row_free (Row *row)
{
    g_clear_signal_handler (&row->changed_id, row->file);
    g_clear_object (&row->file);
    g_free (row);
}

static Row *
get_row (GtkWidget *child)
{
    return g_object_get_data (G_OBJECT (child), "side-column-row");
}

static void
update_row (GtkWidget *child)
{
    Row *row = get_row (child);
    NautilusSideColumn *self = NAUTILUS_SIDE_COLUMN (g_object_get_data (G_OBJECT (child), "side-column"));
    g_autoptr (GdkPaintable) paintable = NULL;

    if (row->file == NULL || nautilus_file_is_gone (row->file))
    {
        return;
    }

    paintable = nautilus_file_get_icon_paintable (row->file, self->icon_size,
                                                  gtk_widget_get_scale_factor (child),
                                                  NAUTILUS_FILE_ICON_FLAGS_USE_THUMBNAILS);
    gtk_picture_set_paintable (GTK_PICTURE (row->icon), paintable);
    gtk_widget_set_size_request (gtk_widget_get_parent (row->icon), self->icon_size, self->icon_size);
    gtk_label_set_text (GTK_LABEL (row->label), nautilus_file_get_display_name (row->file));
    gtk_widget_set_visible (row->arrow, nautilus_file_is_directory (row->file));
}

static gboolean
on_label_query_tooltip (GtkLabel   *label,
                        int         x,
                        int         y,
                        gboolean    keyboard_tip,
                        GtkTooltip *tooltip)
{
    if (!pango_layout_is_ellipsized (gtk_label_get_layout (label)))
    {
        return FALSE;
    }

    gtk_tooltip_set_text (tooltip, gtk_label_get_text (label));
    return TRUE;
}

static void
on_setup (GtkSignalListItemFactory *factory,
          GtkListItem              *listitem,
          NautilusSideColumn       *self)
{
    GtkWidget *child = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *icon_box = adw_bin_new ();
    Row *row = g_new0 (Row, 1);

    row->icon = gtk_picture_new ();
    gtk_picture_set_can_shrink (GTK_PICTURE (row->icon), FALSE);
    gtk_widget_set_halign (row->icon, GTK_ALIGN_CENTER);
    gtk_widget_set_valign (row->icon, GTK_ALIGN_CENTER);
    adw_bin_set_child (ADW_BIN (icon_box), row->icon);
    gtk_box_append (GTK_BOX (child), icon_box);

    row->label = gtk_label_new (NULL);
    gtk_label_set_ellipsize (GTK_LABEL (row->label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_xalign (GTK_LABEL (row->label), 0.0);
    gtk_widget_set_hexpand (row->label, TRUE);
    gtk_widget_set_has_tooltip (row->label, TRUE);
    g_signal_connect (row->label, "query-tooltip", G_CALLBACK (on_label_query_tooltip), NULL);
    gtk_box_append (GTK_BOX (child), row->label);

    row->arrow = gtk_image_new_from_icon_name ("go-next-symbolic");
    gtk_widget_add_css_class (row->arrow, "dim-label");
    gtk_box_append (GTK_BOX (child), row->arrow);

    gtk_widget_add_css_class (child, "side-column-row");
    g_object_set_data_full (G_OBJECT (child), "side-column-row", row, (GDestroyNotify) row_free);
    g_object_set_data (G_OBJECT (child), "side-column", self);
    gtk_list_item_set_child (listitem, child);
}

static void
on_bind (GtkSignalListItemFactory *factory,
         GtkListItem              *listitem,
         NautilusSideColumn       *self)
{
    GtkWidget *child = gtk_list_item_get_child (listitem);
    Row *row = get_row (child);

    row->file = g_object_ref (NAUTILUS_FILE (gtk_list_item_get_item (listitem)));
    row->changed_id = g_signal_connect_swapped (row->file, "changed", G_CALLBACK (update_row), child);
    update_row (child);
    gtk_list_item_set_accessible_label (listitem, nautilus_file_get_display_name (row->file));
}

static void
on_unbind (GtkSignalListItemFactory *factory,
           GtkListItem              *listitem,
           NautilusSideColumn       *self)
{
    GtkWidget *child = gtk_list_item_get_child (listitem);
    Row *row = child != NULL ? get_row (child) : NULL;

    if (row != NULL)
    {
        g_clear_signal_handler (&row->changed_id, row->file);
        g_clear_object (&row->file);
    }
}

static void
update_highlight (NautilusSideColumn *self,
                  gboolean            scroll)
{
    guint n_items = g_list_model_get_n_items (G_LIST_MODEL (self->selection));
    NautilusFile *selected = gtk_single_selection_get_selected_item (self->selection);

    if (self->highlighted == NULL)
    {
        gtk_single_selection_set_selected (self->selection, GTK_INVALID_LIST_POSITION);
        return;
    }

    if (selected != NULL && !scroll)
    {
        g_autoptr (GFile) location = nautilus_file_get_location (selected);

        if (g_file_equal (location, self->highlighted))
        {
            return;
        }
    }

    for (guint i = 0; i < n_items; i++)
    {
        g_autoptr (NautilusFile) file = g_list_model_get_item (G_LIST_MODEL (self->selection), i);
        g_autoptr (GFile) location = nautilus_file_get_location (file);

        if (g_file_equal (location, self->highlighted))
        {
            gtk_single_selection_set_selected (self->selection, i);
            gtk_list_view_scroll_to (self->list_view, i, GTK_LIST_SCROLL_NONE, NULL);
            return;
        }
    }

    gtk_single_selection_set_selected (self->selection, GTK_INVALID_LIST_POSITION);
}

static void
update_files (NautilusDirectory *directory,
              GList             *files,
              gpointer           user_data)
{
    NautilusSideColumn *self = NAUTILUS_SIDE_COLUMN (user_data);
    gboolean show_hidden = g_settings_get_boolean (nautilus_preferences,
                                                   NAUTILUS_PREFERENCES_SHOW_HIDDEN_FILES);
    g_autoptr (GPtrArray) added = g_ptr_array_new ();

    for (GList *l = files; l != NULL; l = l->next)
    {
        NautilusFile *file = NAUTILUS_FILE (l->data);
        gboolean is_listed = g_hash_table_contains (self->files, file);
        gboolean should_list = !nautilus_file_is_gone (file) &&
                               nautilus_directory_contains_file (self->directory, file) &&
                               nautilus_file_should_show (file, show_hidden);

        if (should_list && !is_listed)
        {
            g_hash_table_add (self->files, g_object_ref (file));
            g_ptr_array_add (added, file);
        }
        else if (!should_list && is_listed)
        {
            guint position;

            if (g_list_store_find (self->store, file, &position))
            {
                g_list_store_remove (self->store, position);
            }
            g_hash_table_remove (self->files, file);
        }
    }

    if (added->len > 0)
    {
        g_list_store_splice (self->store, g_list_model_get_n_items (G_LIST_MODEL (self->store)), 0,
                             added->pdata, added->len);
    }

    update_highlight (self, FALSE);
    gtk_widget_set_visible (self->empty_label,
                            nautilus_directory_are_all_files_seen (self->directory) &&
                            g_list_model_get_n_items (G_LIST_MODEL (self->store)) == 0);
}

static void
on_done_loading (NautilusSideColumn *self)
{
    update_files (self->directory, NULL, self);
}

static void
start_monitoring (NautilusSideColumn *self)
{
    NautilusFileAttributes attributes = NAUTILUS_FILE_ATTRIBUTES_FOR_ICON |
                                        NAUTILUS_FILE_ATTRIBUTE_INFO;

    nautilus_directory_file_monitor_add (self->directory, self,
                                         g_settings_get_boolean (nautilus_preferences,
                                                                 NAUTILUS_PREFERENCES_SHOW_HIDDEN_FILES),
                                         attributes, update_files, self);
    update_files (self->directory, NULL, self);
}

static void
on_show_hidden_changed (NautilusSideColumn *self)
{
    nautilus_directory_file_monitor_remove (self->directory, self);
    g_list_store_remove_all (self->store);
    g_hash_table_remove_all (self->files);
    start_monitoring (self);
}

/* Finds the row at the given point of the column. */
static GtkWidget *
pick_row (NautilusSideColumn *self,
          double              x,
          double              y)
{
    GtkWidget *widget = gtk_widget_pick (GTK_WIDGET (self), x, y, GTK_PICK_DEFAULT);

    while (widget != NULL && widget != GTK_WIDGET (self))
    {
        GtkWidget *child = gtk_widget_get_first_child (widget);

        if (get_row (widget) != NULL)
        {
            return widget;
        }
        if (child != NULL && get_row (child) != NULL)
        {
            /* Padding around the row */
            return child;
        }
        widget = gtk_widget_get_parent (widget);
    }

    return NULL;
}

static void
on_pressed (GtkGestureClick    *gesture,
            int                 n_press,
            double              x,
            double              y,
            NautilusSideColumn *self)
{
    GtkWidget *row = pick_row (self, x, y);

    /* Always claim it, such that the view doesn't take this as a click on the
     * background of the current folder. */
    gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_CLAIMED);

    if (n_press == 1)
    {
        g_signal_emit (self, signals[PRESSED], 0, row != NULL ? get_row (row)->file : NULL);
    }
}

static void
set_drop_row (NautilusSideColumn *self,
              GtkWidget          *row)
{
    GtkWidget *list_row = row != NULL ? gtk_widget_get_parent (row) : NULL;

    if (self->drop_row == list_row)
    {
        return;
    }

    if (self->drop_row != NULL)
    {
        gtk_widget_unset_state_flags (self->drop_row, GTK_STATE_FLAG_DROP_ACTIVE);
    }
    g_set_weak_pointer (&self->drop_row, list_row);
    if (self->drop_row != NULL)
    {
        gtk_widget_set_state_flags (self->drop_row, GTK_STATE_FLAG_DROP_ACTIVE, FALSE);
    }
}

static GdkDragAction
on_drop_motion (GtkDropTarget      *target,
                double              x,
                double              y,
                NautilusSideColumn *self)
{
    GtkWidget *row = pick_row (self, x, y);

    if (row != NULL && !nautilus_file_is_directory (get_row (row)->file))
    {
        row = NULL;
    }

    g_clear_object (&self->drop_file);
    self->drop_file = row != NULL ?
                      g_object_ref (get_row (row)->file) :
                      nautilus_directory_get_corresponding_file (self->directory);
    set_drop_row (self, row);

    return nautilus_list_base_get_preferred_action (self->drop_file,
                                                    gtk_drop_target_get_value (target));
}

static void
on_drop_leave (GtkDropTarget      *target,
               NautilusSideColumn *self)
{
    set_drop_row (self, NULL);
}

static gboolean
on_drop (GtkDropTarget      *target,
         const GValue       *value,
         double              x,
         double              y,
         NautilusSideColumn *self)
{
    GdkDrop *drop = gtk_drop_target_get_current_drop (target);
    GdkDragAction actions = gdk_drop_get_actions (drop);
    g_autoptr (GFile) location = NULL;
    gboolean accepted = FALSE;

    on_drop_motion (target, x, y, self);
    set_drop_row (self, NULL);

    if (nautilus_list_base_get_preferred_action (self->drop_file, value) == 0)
    {
        return FALSE;
    }

#ifdef GDK_WINDOWING_X11
    if (GDK_IS_X11_DISPLAY (gtk_widget_get_display (GTK_WIDGET (self))))
    {
        /* Same workaround as in NautilusListBase. */
        GdkDrag *drag = gdk_drop_get_drag (drop);
        actions = drag != NULL ? gdk_drag_get_selected_action (drag) : GDK_ACTION_COPY;
    }
#endif

    location = nautilus_file_get_location (self->drop_file);
    g_signal_emit (self, signals[PERFORM_DROP], 0, value, actions, location, &accepted);

    return accepted;
}

NautilusDirectory *
nautilus_side_column_get_directory (NautilusSideColumn *self)
{
    return self->directory;
}

/* Returns: (transfer full) (nullable) */
NautilusFile *
nautilus_side_column_get_first_file (NautilusSideColumn *self)
{
    return g_list_model_get_item (G_LIST_MODEL (self->selection), 0);
}

void
nautilus_side_column_set_highlighted (NautilusSideColumn *self,
                                      GFile              *location)
{
    if (g_set_object (&self->highlighted, location))
    {
        update_highlight (self, TRUE);
    }
}

void
nautilus_side_column_set_icon_size (NautilusSideColumn *self,
                                    guint               icon_size)
{
    guint n_items = g_list_model_get_n_items (G_LIST_MODEL (self->store));

    if (self->icon_size == icon_size)
    {
        return;
    }

    self->icon_size = icon_size;

    if (n_items > 0)
    {
        /* Bind all the rows again */
        gtk_list_view_set_model (self->list_view, NULL);
        gtk_list_view_set_model (self->list_view, GTK_SELECTION_MODEL (self->selection));
    }
}

static void
nautilus_side_column_dispose (GObject *object)
{
    NautilusSideColumn *self = NAUTILUS_SIDE_COLUMN (object);

    if (self->directory != NULL)
    {
        g_signal_handlers_disconnect_by_data (self->directory, self);
        nautilus_directory_file_monitor_remove (self->directory, self);
        g_clear_object (&self->directory);
    }

    g_clear_weak_pointer (&self->drop_row);
    g_clear_object (&self->drop_file);
    g_clear_object (&self->highlighted);
    g_clear_object (&self->store);
    g_clear_object (&self->selection);
    g_clear_pointer (&self->files, g_hash_table_unref);

    G_OBJECT_CLASS (nautilus_side_column_parent_class)->dispose (object);
}

static void
nautilus_side_column_class_init (NautilusSideColumnClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);

    object_class->dispose = nautilus_side_column_dispose;

    /* The file is NULL if the background was pressed. */
    signals[PRESSED] = g_signal_new ("pressed",
                                     G_TYPE_FROM_CLASS (klass),
                                     G_SIGNAL_RUN_LAST,
                                     0, NULL, NULL, NULL,
                                     G_TYPE_NONE, 1, NAUTILUS_TYPE_FILE);
    signals[PERFORM_DROP] = g_signal_new ("perform-drop",
                                          G_TYPE_FROM_CLASS (klass),
                                          G_SIGNAL_RUN_LAST,
                                          0, NULL, NULL, NULL,
                                          G_TYPE_BOOLEAN, 3,
                                          G_TYPE_VALUE, GDK_TYPE_DRAG_ACTION, G_TYPE_FILE);
}

static void
nautilus_side_column_init (NautilusSideColumn *self)
{
    self->icon_size = 16;
    self->files = g_hash_table_new_full (NULL, NULL, g_object_unref, NULL);
    self->store = g_list_store_new (NAUTILUS_TYPE_FILE);
}

NautilusSideColumn *
nautilus_side_column_new (NautilusDirectory *directory,
                          GtkSorter         *sorter)
{
    NautilusSideColumn *self = g_object_new (NAUTILUS_TYPE_SIDE_COLUMN, NULL);
    GtkListItemFactory *factory = gtk_signal_list_item_factory_new ();
    GtkWidget *scrolled_window = gtk_scrolled_window_new ();
    GtkWidget *overlay = gtk_overlay_new ();
    GtkSortListModel *sort_model;
    GtkGesture *click;
    GtkDropTarget *drop_target;

    self->directory = g_object_ref (directory);

    sort_model = gtk_sort_list_model_new (G_LIST_MODEL (g_object_ref (self->store)), g_object_ref (sorter));
    self->selection = gtk_single_selection_new (NULL);
    gtk_single_selection_set_autoselect (self->selection, FALSE);
    gtk_single_selection_set_can_unselect (self->selection, TRUE);
    gtk_single_selection_set_model (self->selection, G_LIST_MODEL (sort_model));
    g_object_unref (sort_model);

    g_signal_connect (factory, "setup", G_CALLBACK (on_setup), self);
    g_signal_connect (factory, "bind", G_CALLBACK (on_bind), self);
    g_signal_connect (factory, "unbind", G_CALLBACK (on_unbind), self);
    self->list_view = GTK_LIST_VIEW (gtk_list_view_new (GTK_SELECTION_MODEL (g_object_ref (self->selection)),
                                                        factory));
    /* Keyboard navigation happens in the current folder's column. */
    gtk_widget_set_can_focus (GTK_WIDGET (self->list_view), FALSE);

    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scrolled_window), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scrolled_window), GTK_WIDGET (self->list_view));
    gtk_overlay_set_child (GTK_OVERLAY (overlay), scrolled_window);

    self->empty_label = gtk_label_new (_("Folder is Empty"));
    gtk_widget_add_css_class (self->empty_label, "dim-label");
    gtk_widget_set_halign (self->empty_label, GTK_ALIGN_CENTER);
    gtk_widget_set_valign (self->empty_label, GTK_ALIGN_CENTER);
    gtk_widget_set_can_target (self->empty_label, FALSE);
    gtk_widget_set_visible (self->empty_label, FALSE);
    gtk_overlay_add_overlay (GTK_OVERLAY (overlay), self->empty_label);

    adw_bin_set_child (ADW_BIN (self), overlay);

    /* In the capture phase, because GtkListView's own click handling would
     * change the highlighted item. */
    click = gtk_gesture_click_new ();
    gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (click), 0);
    gtk_event_controller_set_propagation_phase (GTK_EVENT_CONTROLLER (click), GTK_PHASE_CAPTURE);
    g_signal_connect (click, "pressed", G_CALLBACK (on_pressed), self);
    gtk_widget_add_controller (GTK_WIDGET (self), GTK_EVENT_CONTROLLER (click));

    drop_target = gtk_drop_target_new (G_TYPE_INVALID, GDK_ACTION_ALL);
    gtk_drop_target_set_preload (drop_target, TRUE);
    gtk_drop_target_set_gtypes (drop_target, (GType[3]) { GDK_TYPE_TEXTURE, GDK_TYPE_FILE_LIST, G_TYPE_STRING }, 3);
    g_signal_connect (drop_target, "enter", G_CALLBACK (on_drop_motion), self);
    g_signal_connect (drop_target, "motion", G_CALLBACK (on_drop_motion), self);
    g_signal_connect (drop_target, "leave", G_CALLBACK (on_drop_leave), self);
    g_signal_connect (drop_target, "drop", G_CALLBACK (on_drop), self);
    gtk_widget_add_controller (GTK_WIDGET (self), GTK_EVENT_CONTROLLER (drop_target));

    g_signal_connect (self->directory, "files-added", G_CALLBACK (update_files), self);
    g_signal_connect (self->directory, "files-changed", G_CALLBACK (update_files), self);
    g_signal_connect_swapped (self->directory, "done-loading", G_CALLBACK (on_done_loading), self);
    g_signal_connect_object (nautilus_preferences, "changed::" NAUTILUS_PREFERENCES_SHOW_HIDDEN_FILES,
                             G_CALLBACK (on_show_hidden_changed), self, G_CONNECT_SWAPPED);
    start_monitoring (self);

    return self;
}
