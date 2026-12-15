/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "nautilus-columns-view.h"

#include "nautilus-directory.h"
#include "nautilus-global-preferences.h"
#include "nautilus-name-cell.h"
#include "nautilus-scheme.h"
#include "nautilus-side-column.h"
#include "nautilus-transition-bin.h"
#include "nautilus-window-slot.h"

/* Avoids loading every folder which is passed over with the arrow keys. */
#define CHILD_COLUMN_DELAY_MS 80

#define MIN_COLUMN_WIDTH 120
#define MAX_COLUMN_WIDTH 800

/**
 * NautilusColumnsView:
 *
 * Miller columns. The current folder is one of the columns, and it's the only
 * one which shows the view's model, so it works like in any other view. The
 * columns before it show the folders which contain it. If a single folder is
 * selected, the column after it shows the contents of that folder.
 *
 * Clicking an item in one of the other columns makes that column's folder the
 * current one.
 */
struct _NautilusColumnsView
{
    NautilusSortedListBase parent_instance;

    GtkWidget *box;
    GPtrArray *frames; /* All the column frames, from left to right. */

    /* Outermost folder first. */
    GPtrArray *parent_columns;
    NautilusSideColumn *child_column;

    GtkWidget *overlay;
    GtkListView *view_ui;

    GtkSorter *side_sorter;

    int column_width;
    int drag_start_width;

    guint child_column_timeout_id;
    guint scroll_tick_id;
    guint scroll_ticks_left;
    AdwAnimation *scroll_animation;

    NautilusViewModel *connected_model;

    /* To make double clicks work in the side columns, given that the first
     * click already replaces them. */
    NautilusFile *pressed_file;
    gboolean activate_when_selected;
};

G_DEFINE_FINAL_TYPE (NautilusColumnsView, nautilus_columns_view, NAUTILUS_TYPE_SORTED_LIST_BASE)

#define get_view_item(li) \
        (NAUTILUS_VIEW_ITEM (gtk_tree_list_row_get_item (GTK_TREE_LIST_ROW (gtk_list_item_get_item (li)))))

/* Returns: (transfer full) (nullable): the selected file, if it's only one. */
static NautilusFile *
get_single_selected_file (NautilusColumnsView *self)
{
    NautilusViewModel *model = nautilus_list_base_get_model (NAUTILUS_LIST_BASE (self));
    g_autoptr (GtkBitset) selection = NULL;
    g_autoptr (GtkTreeListRow) row = NULL;
    g_autoptr (NautilusViewItem) item = NULL;

    if (model == NULL)
    {
        return NULL;
    }

    selection = gtk_selection_model_get_selection (GTK_SELECTION_MODEL (model));
    if (gtk_bitset_get_size (selection) != 1)
    {
        return NULL;
    }

    row = g_list_model_get_item (G_LIST_MODEL (model), gtk_bitset_get_minimum (selection));
    if (row == NULL)
    {
        return NULL;
    }

    item = NAUTILUS_VIEW_ITEM (gtk_tree_list_row_get_item (row));

    return g_object_ref (nautilus_view_item_get_file (item));
}

static void
open_location (NautilusColumnsView *self,
               GFile               *location,
               NautilusFile        *file_to_select)
{
    GtkWidget *slot = gtk_widget_get_ancestor (GTK_WIDGET (self), NAUTILUS_TYPE_WINDOW_SLOT);
    g_autoptr (GList) selection = file_to_select != NULL ? g_list_prepend (NULL, file_to_select) : NULL;

    g_return_if_fail (slot != NULL);

    nautilus_window_slot_open_location_full (NAUTILUS_WINDOW_SLOT (slot), location, 0, selection);
}

static void
apply_column_width (NautilusColumnsView *self)
{
    for (guint i = 0; i < self->frames->len; i++)
    {
        GtkWidget *clamp = g_ptr_array_index (self->frames, i);

        gtk_widget_set_size_request (clamp, self->column_width, -1);
        adw_clamp_set_maximum_size (ADW_CLAMP (clamp), self->column_width);
        adw_clamp_set_tightening_threshold (ADW_CLAMP (clamp), self->column_width);
    }
}

static void
on_resize_begin (GtkGestureDrag      *gesture,
                 double               start_x,
                 double               start_y,
                 NautilusColumnsView *self)
{
    gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    self->drag_start_width = self->column_width;
}

static void
on_resize_update (GtkGestureDrag      *gesture,
                  double               offset_x,
                  double               offset_y,
                  NautilusColumnsView *self)
{
    /* The handle moves along with the pointer, so the offset is relative to
     * the width that the columns have now. */
    GtkWidget *handle = gtk_event_controller_get_widget (GTK_EVENT_CONTROLLER (gesture));
    GtkWidget *frame = gtk_widget_get_ancestor (handle, ADW_TYPE_CLAMP);
    double start_x;
    graphene_point_t point;

    gtk_gesture_drag_get_start_point (gesture, &start_x, NULL);
    if (!gtk_widget_compute_point (handle, frame,
                                   &GRAPHENE_POINT_INIT (start_x + offset_x, 0), &point))
    {
        return;
    }

    if (gtk_widget_get_direction (GTK_WIDGET (self)) == GTK_TEXT_DIR_RTL)
    {
        point.x = gtk_widget_get_width (frame) - point.x;
    }

    self->column_width = CLAMP ((int) point.x, MIN_COLUMN_WIDTH, MAX_COLUMN_WIDTH);
    apply_column_width (self);
}

static void
on_resize_end (GtkGestureDrag      *gesture,
               double               offset_x,
               double               offset_y,
               NautilusColumnsView *self)
{
    if (self->column_width != self->drag_start_width)
    {
        g_settings_set_int (nautilus_preferences,
                            NAUTILUS_PREFERENCES_COLUMNS_VIEW_COLUMN_WIDTH,
                            self->column_width);
    }
}

/* Puts the widget in a column of fixed width, with a handle to resize it. */
static void
add_column (NautilusColumnsView *self,
            GtkWidget           *child,
            guint                position)
{
    GtkWidget *clamp = adw_clamp_new ();
    GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *handle = adw_bin_new ();
    GtkGesture *drag = gtk_gesture_drag_new ();

    gtk_widget_set_hexpand (child, TRUE);
    gtk_box_append (GTK_BOX (box), child);

    adw_bin_set_child (ADW_BIN (handle), gtk_separator_new (GTK_ORIENTATION_VERTICAL));
    gtk_widget_set_halign (gtk_widget_get_first_child (handle), GTK_ALIGN_END);
    gtk_widget_set_size_request (handle, 7, -1);
    gtk_widget_set_cursor_from_name (handle, "col-resize");
    g_signal_connect (drag, "drag-begin", G_CALLBACK (on_resize_begin), self);
    g_signal_connect (drag, "drag-update", G_CALLBACK (on_resize_update), self);
    g_signal_connect (drag, "drag-end", G_CALLBACK (on_resize_end), self);
    gtk_widget_add_controller (handle, GTK_EVENT_CONTROLLER (drag));
    gtk_box_append (GTK_BOX (box), handle);

    adw_clamp_set_unit (ADW_CLAMP (clamp), ADW_LENGTH_UNIT_PX);
    adw_clamp_set_child (ADW_CLAMP (clamp), box);

    gtk_box_insert_child_after (GTK_BOX (self->box), clamp,
                                position > 0 ? g_ptr_array_index (self->frames, position - 1) : NULL);
    g_ptr_array_insert (self->frames, position, clamp);
    apply_column_width (self);
}

static void
remove_column (NautilusColumnsView *self,
               guint                position)
{
    GtkWidget *clamp = g_ptr_array_index (self->frames, position);

    g_ptr_array_remove_index (self->frames, position);
    gtk_box_remove (GTK_BOX (self->box), clamp);
}

static gboolean
scroll_to_end (GtkWidget     *widget,
               GdkFrameClock *frame_clock,
               gpointer       user_data)
{
    NautilusColumnsView *self = NAUTILUS_COLUMNS_VIEW (widget);
    GtkWidget *scrolled_window = nautilus_list_base_get_scrolled_window (NAUTILUS_LIST_BASE (self));
    GtkAdjustment *adjustment = gtk_scrolled_window_get_hadjustment (GTK_SCROLLED_WINDOW (scrolled_window));
    gboolean is_rtl = gtk_widget_get_direction (widget) == GTK_TEXT_DIR_RTL;
    double value = is_rtl ? 0 :
                   gtk_adjustment_get_upper (adjustment) - gtk_adjustment_get_page_size (adjustment);

    if (!nautilus_transitions_enabled (widget))
    {
        gtk_adjustment_set_value (adjustment, value);
    }
    else if (self->scroll_ticks_left == 1 && value != gtk_adjustment_get_value (adjustment))
    {
        /* The size of the contents is final now. */
        adw_timed_animation_set_value_from (ADW_TIMED_ANIMATION (self->scroll_animation),
                                            gtk_adjustment_get_value (adjustment));
        adw_timed_animation_set_value_to (ADW_TIMED_ANIMATION (self->scroll_animation), value);
        adw_animation_play (self->scroll_animation);
    }

    if (--self->scroll_ticks_left > 0)
    {
        return G_SOURCE_CONTINUE;
    }

    self->scroll_tick_id = 0;
    return G_SOURCE_REMOVE;
}

static void
on_scroll_animation_value (double   value,
                           gpointer user_data)
{
    GtkWidget *scrolled_window = nautilus_list_base_get_scrolled_window (NAUTILUS_LIST_BASE (user_data));

    gtk_adjustment_set_value (gtk_scrolled_window_get_hadjustment (GTK_SCROLLED_WINDOW (scrolled_window)),
                              value);
}

static void
schedule_scroll_to_end (NautilusColumnsView *self)
{
    adw_animation_pause (self->scroll_animation);

    /* The new columns are only allocated in the next frame. */
    self->scroll_ticks_left = 3;
    if (self->scroll_tick_id == 0)
    {
        self->scroll_tick_id = gtk_widget_add_tick_callback (GTK_WIDGET (self), scroll_to_end, NULL, NULL);
    }
}

static void
on_side_column_pressed (NautilusSideColumn  *column,
                        NautilusFile        *file,
                        NautilusColumnsView *self)
{
    g_autoptr (GFile) location = nautilus_directory_get_location (nautilus_side_column_get_directory (column));

    g_set_object (&self->pressed_file, file);
    open_location (self, location, file);
}

static gboolean
on_side_column_drop (NautilusSideColumn  *column,
                     const GValue        *value,
                     GdkDragAction        action,
                     GFile               *location,
                     NautilusColumnsView *self)
{
    gboolean accepted = FALSE;

    g_signal_emit_by_name (self, "perform-drop", value, action, location, &accepted);

    return accepted;
}

static NautilusSideColumn *
create_side_column (NautilusColumnsView *self,
                    NautilusDirectory   *directory)
{
    NautilusSideColumn *column = nautilus_side_column_new (directory, self->side_sorter);
    guint icon_size;

    g_object_get (self, "icon-size", &icon_size, NULL);
    nautilus_side_column_set_icon_size (column, icon_size);
    g_signal_connect_object (column, "pressed",
                             G_CALLBACK (on_side_column_pressed), self, G_CONNECT_DEFAULT);
    g_signal_connect_object (column, "perform-drop",
                             G_CALLBACK (on_side_column_drop), self, G_CONNECT_DEFAULT);

    return column;
}

static void
set_child_directory (NautilusColumnsView *self,
                     NautilusDirectory   *directory)
{
    NautilusDirectory *current = self->child_column != NULL ?
                                 nautilus_side_column_get_directory (self->child_column) :
                                 NULL;

    gboolean is_replacing = self->child_column != NULL;

    if (current == directory)
    {
        return;
    }

    if (self->child_column != NULL)
    {
        self->child_column = NULL;
        remove_column (self, self->frames->len - 1);
    }

    if (directory != NULL)
    {
        NautilusTransitionBin *bin;

        self->child_column = create_side_column (self, directory);
        bin = nautilus_transition_bin_new ();
        adw_bin_set_child (ADW_BIN (bin), GTK_WIDGET (self->child_column));
        add_column (self, GTK_WIDGET (bin), self->frames->len);
        if (!is_replacing)
        {
            /* Not when moving through a list of folders, it'd be distracting. */
            nautilus_transition_bin_prepare (bin, NAUTILUS_TRANSITION_SLIDE_IN);
            nautilus_transition_bin_run (bin);
        }
        schedule_scroll_to_end (self);
    }
}

static void
update_child_column (gpointer user_data)
{
    NautilusColumnsView *self = NAUTILUS_COLUMNS_VIEW (user_data);
    g_autoptr (NautilusFile) file = get_single_selected_file (self);
    g_autoptr (NautilusDirectory) directory = NULL;

    self->child_column_timeout_id = 0;

    if (file != NULL && nautilus_file_is_directory (file))
    {
        g_autoptr (GFile) location = nautilus_file_get_activation_location (file);

        directory = nautilus_directory_get (location);
    }

    set_child_directory (self, directory);
}

static void
on_selection_changed (NautilusColumnsView *self)
{
    if (self->activate_when_selected)
    {
        g_autoptr (NautilusFile) file = get_single_selected_file (self);

        if (file != NULL && file == self->pressed_file)
        {
            self->activate_when_selected = FALSE;
            nautilus_list_base_activate_selection (NAUTILUS_LIST_BASE (self), FALSE);
        }
    }

    g_clear_handle_id (&self->child_column_timeout_id, g_source_remove);
    self->child_column_timeout_id = g_timeout_add_once (CHILD_COLUMN_DELAY_MS, update_child_column, self);
}

static void
on_model_changed (NautilusColumnsView *self)
{
    if (self->connected_model != NULL)
    {
        g_signal_handlers_disconnect_by_func (self->connected_model, on_selection_changed, self);
    }

    g_set_object (&self->connected_model, nautilus_list_base_get_model (NAUTILUS_LIST_BASE (self)));

    if (self->connected_model != NULL)
    {
        g_signal_connect_object (self->connected_model, "selection-changed",
                                 G_CALLBACK (on_selection_changed), self, G_CONNECT_SWAPPED);
        on_selection_changed (self);
    }
}

/* Returns the folders which contain the location, outermost first. */
static GPtrArray *
get_parent_locations (GFile *location)
{
    GPtrArray *locations = g_ptr_array_new_with_free_func (g_object_unref);
    g_autoptr (GFile) home = g_file_new_for_path (g_get_home_dir ());
    g_autoptr (GFile) current = g_object_ref (location);

    if (g_file_has_uri_scheme (location, SCHEME_SEARCH))
    {
        return locations;
    }

    /* Like in the path bar, the home folder is the outermost one. */
    while (!g_file_equal (current, home))
    {
        GFile *parent = g_file_get_parent (current);

        if (parent == NULL)
        {
            break;
        }

        g_ptr_array_insert (locations, 0, g_object_ref (parent));
        g_set_object (&current, parent);
        g_object_unref (parent);
    }

    return locations;
}

static void
update_parent_columns (NautilusColumnsView *self,
                       GFile               *location)
{
    g_autoptr (GPtrArray) locations = get_parent_locations (location);
    guint n_reused = 0;

    /* Keep the columns in common with the previous location. */
    while (n_reused < locations->len && n_reused < self->parent_columns->len)
    {
        NautilusSideColumn *column = g_ptr_array_index (self->parent_columns, n_reused);
        g_autoptr (GFile) column_location =
            nautilus_directory_get_location (nautilus_side_column_get_directory (column));

        if (!g_file_equal (column_location, g_ptr_array_index (locations, n_reused)))
        {
            break;
        }
        n_reused++;
    }

    while (self->parent_columns->len > n_reused)
    {
        guint last = self->parent_columns->len - 1;

        g_ptr_array_remove_index (self->parent_columns, last);
        remove_column (self, last);
    }

    for (guint i = n_reused; i < locations->len; i++)
    {
        g_autoptr (NautilusDirectory) directory = nautilus_directory_get (g_ptr_array_index (locations, i));
        NautilusSideColumn *column = create_side_column (self, directory);

        g_ptr_array_add (self->parent_columns, column);
        add_column (self, GTK_WIDGET (column), i);
    }

    for (guint i = 0; i < locations->len; i++)
    {
        nautilus_side_column_set_highlighted (g_ptr_array_index (self->parent_columns, i),
                                              i + 1 < locations->len ?
                                              g_ptr_array_index (locations, i + 1) :
                                              location);
    }
}

static void
real_setup_directory (NautilusListBase  *list_base,
                      NautilusDirectory *directory)
{
    NautilusColumnsView *self = NAUTILUS_COLUMNS_VIEW (list_base);
    g_autoptr (GFile) location = nautilus_directory_get_location (directory);

    NAUTILUS_LIST_BASE_CLASS (nautilus_columns_view_parent_class)->setup_directory (list_base, directory);

    set_child_directory (self, NULL);
    update_parent_columns (self, location);
    schedule_scroll_to_end (self);

    /* The selection may be there already when switching from another view. */
    on_selection_changed (self);
}

static gboolean
go_to_parent (GtkWidget *widget,
              GVariant  *args,
              gpointer   user_data)
{
    NautilusColumnsView *self = NAUTILUS_COLUMNS_VIEW (user_data);
    NautilusFile *directory_as_file = nautilus_list_base_get_directory_as_file (NAUTILUS_LIST_BASE (self));
    g_autoptr (GFile) location = nautilus_file_get_location (directory_as_file);
    g_autoptr (GFile) parent = g_file_get_parent (location);

    if (parent != NULL && !g_file_has_uri_scheme (location, SCHEME_SEARCH))
    {
        open_location (self, parent, directory_as_file);
    }

    return GDK_EVENT_STOP;
}

static gboolean
go_to_child (GtkWidget *widget,
             GVariant  *args,
             gpointer   user_data)
{
    NautilusColumnsView *self = NAUTILUS_COLUMNS_VIEW (user_data);

    if (self->child_column_timeout_id != 0)
    {
        /* Make sure the column is for the current selection. */
        g_clear_handle_id (&self->child_column_timeout_id, g_source_remove);
        update_child_column (self);
    }

    if (self->child_column != NULL)
    {
        g_autoptr (GFile) location =
            nautilus_directory_get_location (nautilus_side_column_get_directory (self->child_column));
        g_autoptr (NautilusFile) first = nautilus_side_column_get_first_file (self->child_column);

        open_location (self, location, first);
    }

    return GDK_EVENT_STOP;
}

static gboolean
on_left_key (GtkWidget *widget,
             GVariant  *args,
             gpointer   user_data)
{
    gboolean is_rtl = gtk_widget_get_direction (widget) == GTK_TEXT_DIR_RTL;

    return is_rtl ? go_to_child (widget, args, user_data) : go_to_parent (widget, args, user_data);
}

static gboolean
on_right_key (GtkWidget *widget,
              GVariant  *args,
              gpointer   user_data)
{
    gboolean is_rtl = gtk_widget_get_direction (widget) == GTK_TEXT_DIR_RTL;

    return is_rtl ? go_to_parent (widget, args, user_data) : go_to_child (widget, args, user_data);
}

/* Sees every click, before the columns do. */
static void
on_any_click_pressed (GtkGestureClick     *gesture,
                      int                  n_press,
                      double               x,
                      double               y,
                      NautilusColumnsView *self)
{
    g_autoptr (NautilusFile) selected = NULL;

    if (n_press == 1)
    {
        g_clear_object (&self->pressed_file);
        self->activate_when_selected = FALSE;
        return;
    }

    if (n_press != 2 || self->pressed_file == NULL)
    {
        return;
    }

    /* Second click on an item of what was a side column until the first one. */
    gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_CLAIMED);

    selected = get_single_selected_file (self);
    if (selected == self->pressed_file)
    {
        nautilus_list_base_activate_selection (NAUTILUS_LIST_BASE (self), FALSE);
    }
    else
    {
        self->activate_when_selected = TRUE;
    }
}

static void
update_arrow (GtkWidget *arrow)
{
    NautilusViewItem *item = g_object_get_data (G_OBJECT (arrow), "item");

    gtk_widget_set_visible (arrow, item != NULL &&
                            nautilus_file_is_directory (nautilus_view_item_get_file (item)));
}

static void
setup_arrow (GtkSignalListItemFactory *factory,
             GtkListItem              *listitem)
{
    NautilusNameCell *cell = NAUTILUS_NAME_CELL (gtk_list_item_get_child (listitem));
    GtkWidget *arrow = gtk_image_new_from_icon_name ("go-next-symbolic");

    gtk_widget_add_css_class (arrow, "dim-label");
    gtk_box_append (GTK_BOX (nautilus_name_cell_get_content (cell)), arrow);
    g_object_set_data (G_OBJECT (listitem), "arrow", arrow);
}

static void
bind_arrow (GtkSignalListItemFactory *factory,
            GtkListItem              *listitem)
{
    GtkWidget *arrow = g_object_get_data (G_OBJECT (listitem), "arrow");

    g_object_set_data_full (G_OBJECT (arrow), "item", get_view_item (listitem), g_object_unref);
    update_arrow (arrow);
}

static int
compare_files (gconstpointer a,
               gconstpointer b,
               gpointer      user_data)
{
    return nautilus_sorted_list_base_compare_files (user_data,
                                                    NAUTILUS_FILE ((gpointer) a),
                                                    NAUTILUS_FILE ((gpointer) b));
}

static void
on_sort_changed (NautilusColumnsView *self)
{
    gtk_sorter_changed (self->side_sorter, GTK_SORTER_CHANGE_DIFFERENT);
}

static void
on_icon_size_changed (NautilusColumnsView *self)
{
    guint icon_size;

    g_object_get (self, "icon-size", &icon_size, NULL);

    for (guint i = 0; i < self->parent_columns->len; i++)
    {
        nautilus_side_column_set_icon_size (g_ptr_array_index (self->parent_columns, i), icon_size);
    }
    if (self->child_column != NULL)
    {
        nautilus_side_column_set_icon_size (self->child_column, icon_size);
    }
}

static void
on_item_activated (NautilusColumnsView *self)
{
    nautilus_list_base_activate_selection (NAUTILUS_LIST_BASE (self), FALSE);
}

static void
real_add_overlay (NautilusListBase *list_base,
                  GtkWidget        *widget)
{
    /* Cover only the column of the current folder. */
    gtk_overlay_add_overlay (GTK_OVERLAY (NAUTILUS_COLUMNS_VIEW (list_base)->overlay), widget);
}

static GtkWidget *
real_get_view_ui (NautilusListBase *list_base)
{
    return GTK_WIDGET (NAUTILUS_COLUMNS_VIEW (list_base)->view_ui);
}

static void
real_scroll_to (NautilusListBase   *list_base,
                guint               position,
                GtkListScrollFlags  flags,
                GtkScrollInfo      *scroll)
{
    gtk_list_view_scroll_to (NAUTILUS_COLUMNS_VIEW (list_base)->view_ui, position, flags, scroll);
}

static gboolean
nautilus_columns_view_grab_focus (GtkWidget *widget)
{
    return gtk_widget_grab_focus (GTK_WIDGET (NAUTILUS_COLUMNS_VIEW (widget)->view_ui));
}

static void
nautilus_columns_view_dispose (GObject *object)
{
    NautilusColumnsView *self = NAUTILUS_COLUMNS_VIEW (object);

    if (self->connected_model != NULL)
    {
        g_signal_handlers_disconnect_by_func (self->connected_model, on_selection_changed, self);
        g_clear_object (&self->connected_model);
    }
    g_clear_handle_id (&self->child_column_timeout_id, g_source_remove);
    if (self->scroll_tick_id != 0)
    {
        gtk_widget_remove_tick_callback (GTK_WIDGET (self), self->scroll_tick_id);
        self->scroll_tick_id = 0;
    }
    if (self->scroll_animation != NULL)
    {
        adw_animation_pause (self->scroll_animation);
        g_clear_object (&self->scroll_animation);
    }
    g_clear_object (&self->pressed_file);

    G_OBJECT_CLASS (nautilus_columns_view_parent_class)->dispose (object);
}

static void
nautilus_columns_view_finalize (GObject *object)
{
    NautilusColumnsView *self = NAUTILUS_COLUMNS_VIEW (object);

    g_clear_object (&self->side_sorter);
    g_clear_pointer (&self->parent_columns, g_ptr_array_unref);
    g_clear_pointer (&self->frames, g_ptr_array_unref);

    G_OBJECT_CLASS (nautilus_columns_view_parent_class)->finalize (object);
}

static void
nautilus_columns_view_class_init (NautilusColumnsViewClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);
    NautilusListBaseClass *list_base_class = NAUTILUS_LIST_BASE_CLASS (klass);
    NautilusSortedListBaseClass *sorted_class = NAUTILUS_SORTED_LIST_BASE_CLASS (klass);

    object_class->dispose = nautilus_columns_view_dispose;
    object_class->finalize = nautilus_columns_view_finalize;

    widget_class->grab_focus = nautilus_columns_view_grab_focus;

    list_base_class->add_overlay = real_add_overlay;
    list_base_class->get_view_ui = real_get_view_ui;
    list_base_class->scroll_to = real_scroll_to;
    list_base_class->setup_directory = real_setup_directory;

    sorted_class->view_id = NAUTILUS_VIEW_COLUMNS_ID;
    sorted_class->zoom_level_key = NAUTILUS_PREFERENCES_COLUMNS_VIEW_ZOOM_LEVEL;
}

static void
nautilus_columns_view_init (NautilusColumnsView *self)
{
    GtkScrolledWindow *scrolled_window =
        GTK_SCROLLED_WINDOW (nautilus_list_base_get_scrolled_window (NAUTILUS_LIST_BASE (self)));
    GtkWidget *column_scrolled_window = gtk_scrolled_window_new ();
    GtkListItemFactory *factory;
    GtkEventController *controller;

    gtk_widget_add_css_class (GTK_WIDGET (self), "nautilus-columns-view");

    self->frames = g_ptr_array_new ();
    self->parent_columns = g_ptr_array_new ();
    self->side_sorter = GTK_SORTER (gtk_custom_sorter_new (compare_files, self, NULL));
    self->column_width = g_settings_get_int (nautilus_preferences,
                                             NAUTILUS_PREFERENCES_COLUMNS_VIEW_COLUMN_WIDTH);

    factory = nautilus_sorted_list_base_create_name_factory (NAUTILUS_SORTED_LIST_BASE (self), -1);
    g_signal_connect (factory, "setup", G_CALLBACK (setup_arrow), NULL);
    g_signal_connect (factory, "bind", G_CALLBACK (bind_arrow), NULL);

    self->view_ui = GTK_LIST_VIEW (gtk_list_view_new (NULL, factory));
    g_object_bind_property (self, "model", self->view_ui, "model", G_BINDING_SYNC_CREATE);
    gtk_list_view_set_enable_rubberband (self->view_ui, TRUE);
    gtk_list_view_set_tab_behavior (self->view_ui, GTK_LIST_TAB_ITEM);
    g_signal_connect_swapped (self->view_ui, "activate", G_CALLBACK (on_item_activated), self);

    nautilus_list_base_setup_gestures (NAUTILUS_LIST_BASE (self));
    nautilus_list_base_setup_background_longpress (NAUTILUS_LIST_BASE (self), GTK_WIDGET (self->view_ui));

    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (column_scrolled_window),
                                    GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (column_scrolled_window), GTK_WIDGET (self->view_ui));
    self->overlay = gtk_overlay_new ();
    gtk_overlay_set_child (GTK_OVERLAY (self->overlay), column_scrolled_window);

    self->box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_halign (self->box, GTK_ALIGN_START);
    add_column (self, self->overlay, 0);
    gtk_scrolled_window_set_policy (scrolled_window, GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_child (scrolled_window, self->box);

    self->scroll_animation = adw_timed_animation_new (GTK_WIDGET (self), 0, 0, 220,
                                                      adw_callback_animation_target_new (on_scroll_animation_value,
                                                                                         self, NULL));

    /* In the capture phase, otherwise GtkListView would take the arrow keys. */
    controller = gtk_shortcut_controller_new ();
    gtk_event_controller_set_propagation_phase (controller, GTK_PHASE_CAPTURE);
    gtk_shortcut_controller_add_shortcut (GTK_SHORTCUT_CONTROLLER (controller),
                                          gtk_shortcut_new (gtk_keyval_trigger_new (GDK_KEY_Left, 0),
                                                            gtk_callback_action_new (on_left_key, self, NULL)));
    gtk_shortcut_controller_add_shortcut (GTK_SHORTCUT_CONTROLLER (controller),
                                          gtk_shortcut_new (gtk_keyval_trigger_new (GDK_KEY_Right, 0),
                                                            gtk_callback_action_new (on_right_key, self, NULL)));
    gtk_widget_add_controller (GTK_WIDGET (self->view_ui), controller);

    controller = GTK_EVENT_CONTROLLER (gtk_gesture_click_new ());
    gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (controller), GDK_BUTTON_PRIMARY);
    gtk_event_controller_set_propagation_phase (controller, GTK_PHASE_CAPTURE);
    g_signal_connect (controller, "pressed", G_CALLBACK (on_any_click_pressed), self);
    gtk_widget_add_controller (GTK_WIDGET (self), controller);

    g_signal_connect (self, "notify::model", G_CALLBACK (on_model_changed), NULL);
    g_signal_connect (self, "notify::icon-size", G_CALLBACK (on_icon_size_changed), NULL);
    g_signal_connect (self, "notify::sort-state", G_CALLBACK (on_sort_changed), NULL);
    g_signal_connect_object (nautilus_preferences,
                             "changed::" NAUTILUS_PREFERENCES_SORT_DIRECTORIES_FIRST,
                             G_CALLBACK (on_sort_changed), self,
                             G_CONNECT_SWAPPED | G_CONNECT_AFTER);
}

NautilusColumnsView *
nautilus_columns_view_new (void)
{
    return g_object_new (NAUTILUS_TYPE_COLUMNS_VIEW, NULL);
}
