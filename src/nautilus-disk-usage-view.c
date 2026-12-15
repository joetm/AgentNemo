/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "nautilus-disk-usage-view.h"

#include <glib/gi18n.h>
#include <math.h>

#include "nautilus-directory.h"
#include "nautilus-disk-usage-scanner.h"
#include "nautilus-global-preferences.h"
#include "nautilus-transition-bin.h"
#include "nautilus-treemap-layout.h"
#include "nautilus-view.h"

/* Wait for this long without changes before measuring, or drawing again. */
#define REFRESH_DELAY_MS 150

#define TILE_RADIUS 4
#define TILE_GAP 2
#define TILE_PADDING 6
#define MIN_VISIBLE_SIZE 3

#define NAUTILUS_TYPE_TREEMAP (nautilus_treemap_get_type())
G_DECLARE_FINAL_TYPE (NautilusTreemap, nautilus_treemap, NAUTILUS, TREEMAP, GtkWidget)

typedef struct
{
    NautilusViewItem *item; /* NULL for the hidden files */
    guint position;         /* In the model */
    NautilusDiskUsageNode *node; /* Owned by the view */
    const char *name;
    graphene_rect_t rect;
    graphene_rect_t *child_rects; /* NULL if the children aren't shown */
    graphene_rect_t from_rect; /* Where it moves from, during animations */
    gboolean is_new; /* It wasn't there before the animation */
} Tile;

/**
 * NautilusDiskUsageView:
 *
 * A treemap with the disk space taken by each item of the folder. Folders show
 * also what is directly inside of them.
 *
 * Sizes are measured in the background and cached until the folder is loaded
 * again.
 */
struct _NautilusDiskUsageView
{
    NautilusSortedListBase parent_instance;

    NautilusTreemap *treemap;
    GtkWidget *spinner;
    GtkWidget *summary_label;

    char *directory_path; /* NULL if it isn't a local folder. */
    GHashTable *nodes; /* URI -> NautilusDiskUsageNode */
    NautilusDiskUsageNode *others; /* What is in the folder but isn't shown */

    GPtrArray *tiles; /* Largest first */
    /* NautilusViewItem (or NULL) -> graphene_rect_t, for animations */
    GHashTable *previous_rects;
    guint64 total_size;
    gboolean has_unmeasured_folders;

    GCancellable *cancellable; /* Not NULL while measuring */
    guint n_pending;
    guint refresh_id;

    NautilusViewModel *connected_model;
};

G_DEFINE_FINAL_TYPE (NautilusDiskUsageView, nautilus_disk_usage_view, NAUTILUS_TYPE_SORTED_LIST_BASE)

static void schedule_refresh (NautilusDiskUsageView *self);

static void
tile_free (Tile *tile)
{
    g_clear_object (&tile->item);
    g_free (tile->child_rects);
    g_free (tile);
}

/*
 * Colors
 *
 * Three hues which can be told apart with any type of color vision, plus
 * neutral ones. They have one variant for each of the light and dark styles.
 */

static GdkRGBA
get_category_color (GtkWidget                 *widget,
                    NautilusDiskUsageCategory  category)
{
    static const char * const colors[][2] =
    {
        [NAUTILUS_DISK_USAGE_MEDIA] = { "#257de0", "#338ced" },
        [NAUTILUS_DISK_USAGE_ARCHIVE] = { "#f47230", "#e76624" },
        [NAUTILUS_DISK_USAGE_DOCUMENT] = { "#00b894", "#00a888" },
    };
    gboolean is_dark = adw_style_manager_get_dark (adw_style_manager_get_default ());
    GdkRGBA color;

    if (category == NAUTILUS_DISK_USAGE_FOLDER || category == NAUTILUS_DISK_USAGE_OTHER)
    {
        gtk_widget_get_color (widget, &color);
        color.alpha = 0.45;
    }
    else
    {
        gdk_rgba_parse (&color, colors[category][is_dark ? 1 : 0]);
    }

    return color;
}

static const char *
get_category_name (NautilusDiskUsageCategory category)
{
    switch (category)
    {
        case NAUTILUS_DISK_USAGE_FOLDER:
        {
            return _("Folder");
        }

        case NAUTILUS_DISK_USAGE_MEDIA:
        {
            /* Translators: category of files which includes pictures, videos and music. */
            return _("Media");
        }

        case NAUTILUS_DISK_USAGE_ARCHIVE:
        {
            /* Translators: category of files which includes compressed files, packages and disk images. */
            return _("Archives");
        }

        case NAUTILUS_DISK_USAGE_DOCUMENT:
        {
            /* Translators: category of files which includes documents and all kinds of text. */
            return _("Documents");
        }

        default:
        {
            /* Translators: category of files which are of any other type. */
            return _("Other");
        }
    }
}

/*
 * Treemap widget
 */

struct _NautilusTreemap
{
    GtkWidget parent_instance;

    NautilusDiskUsageView *view; /* Unowned. NULL after the view is disposed. */

    NautilusViewItem *cursor;

    /* Popovers need a widget to point to, so there is one placed on the tile
     * for which it was last requested. Two, because the position in the parent
     * is expected to be 0, like it is for children of list items. */
    GtkWidget *anchor;
    graphene_rect_t anchor_rect;

    /* For tiles moving to their place. Finished unless it's below 1. */
    AdwAnimation *animation;
    double progress;
};

G_DEFINE_FINAL_TYPE (NautilusTreemap, nautilus_treemap, GTK_TYPE_WIDGET)

static GtkSelectionModel *
get_selection_model (NautilusDiskUsageView *self)
{
    return GTK_SELECTION_MODEL (nautilus_list_base_get_model (NAUTILUS_LIST_BASE (self)));
}

static gboolean
model_has_item_at (NautilusDiskUsageView *self,
                   NautilusViewItem      *item,
                   guint                  position)
{
    g_autoptr (GtkTreeListRow) row = g_list_model_get_item (G_LIST_MODEL (get_selection_model (self)), position);
    g_autoptr (NautilusViewItem) found = row != NULL ? gtk_tree_list_row_get_item (row) : NULL;

    return found == item;
}

/* The tiles may be outdated for a moment after the model changed. */
static guint
get_tile_position (NautilusDiskUsageView *self,
                   Tile                  *tile)
{
    guint n_items = g_list_model_get_n_items (G_LIST_MODEL (get_selection_model (self)));

    if (tile->item == NULL)
    {
        return GTK_INVALID_LIST_POSITION;
    }

    if (model_has_item_at (self, tile->item, tile->position))
    {
        return tile->position;
    }

    for (guint i = 0; i < n_items; i++)
    {
        if (model_has_item_at (self, tile->item, i))
        {
            tile->position = i;
            return i;
        }
    }

    return GTK_INVALID_LIST_POSITION;
}

static gboolean
is_tile_selected (NautilusDiskUsageView *self,
                  Tile                  *tile)
{
    return tile->item != NULL &&
           model_has_item_at (self, tile->item, tile->position) &&
           gtk_selection_model_is_selected (get_selection_model (self), tile->position);
}

static gboolean
is_tile_visible (Tile *tile)
{
    return tile->rect.size.width >= MIN_VISIBLE_SIZE && tile->rect.size.height >= MIN_VISIBLE_SIZE;
}

static Tile *
find_tile_at (NautilusDiskUsageView *self,
              double                 x,
              double                 y)
{
    for (guint i = 0; i < self->tiles->len; i++)
    {
        Tile *tile = g_ptr_array_index (self->tiles, i);

        if (is_tile_visible (tile) &&
            graphene_rect_contains_point (&tile->rect, &GRAPHENE_POINT_INIT (x, y)))
        {
            return tile;
        }
    }

    return NULL;
}

static Tile *
find_tile_for_item (NautilusDiskUsageView *self,
                    NautilusViewItem      *item)
{
    for (guint i = 0; item != NULL && i < self->tiles->len; i++)
    {
        Tile *tile = g_ptr_array_index (self->tiles, i);

        if (tile->item == item)
        {
            return tile;
        }
    }

    return NULL;
}

/* Where to draw the tile now, which is different from its final place if there
 * is an ongoing animation. */
static void
get_drawn_rect (NautilusTreemap *self,
                Tile            *tile,
                graphene_rect_t *rect)
{
    graphene_rect_interpolate (&tile->from_rect, &tile->rect, self->progress, rect);
}

/* Moves something inside of the tile along with it. */
static void
get_drawn_child_rect (const graphene_rect_t *tile_rect,
                      const graphene_rect_t *drawn_rect,
                      const graphene_rect_t *child_rect,
                      graphene_rect_t       *rect)
{
    double scale_x = drawn_rect->size.width / tile_rect->size.width;
    double scale_y = drawn_rect->size.height / tile_rect->size.height;

    *rect = GRAPHENE_RECT_INIT (drawn_rect->origin.x + (child_rect->origin.x - tile_rect->origin.x) * scale_x,
                                drawn_rect->origin.y + (child_rect->origin.y - tile_rect->origin.y) * scale_y,
                                child_rect->size.width * scale_x,
                                child_rect->size.height * scale_y);
}

static void
on_animation_value (double   value,
                    gpointer user_data)
{
    NautilusTreemap *self = NAUTILUS_TREEMAP (user_data);

    self->progress = value;
    gtk_widget_queue_draw (GTK_WIDGET (self));
}

/* Call after changing the tiles, to move them from where they were. */
static void
animate_tiles (NautilusTreemap *self)
{
    NautilusDiskUsageView *view = self->view;
    gboolean has_changes = FALSE;

    adw_animation_pause (self->animation);
    self->progress = 1;

    if (!nautilus_transitions_enabled (GTK_WIDGET (self)))
    {
        return;
    }

    for (guint i = 0; i < view->tiles->len; i++)
    {
        Tile *tile = g_ptr_array_index (view->tiles, i);
        graphene_rect_t *previous_rect = g_hash_table_lookup (view->previous_rects, tile->item);

        if (previous_rect != NULL)
        {
            tile->from_rect = *previous_rect;
        }
        else
        {
            /* Grow in place */
            tile->is_new = TRUE;
            graphene_rect_inset_r (&tile->rect,
                                   tile->rect.size.width * 0.15, tile->rect.size.height * 0.15,
                                   &tile->from_rect);
        }
        has_changes |= !graphene_rect_equal (&tile->from_rect, &tile->rect);
    }

    if (has_changes)
    {
        self->progress = 0;
        adw_animation_play (self->animation);
    }
}

static PangoLayout *
create_tile_layout (GtkWidget  *widget,
                    const char *name,
                    guint64     size,
                    double      width,
                    gboolean    use_two_lines)
{
    PangoLayout *layout = gtk_widget_create_pango_layout (widget, NULL);
    g_autofree char *size_text = g_format_size (size);
    g_autofree char *markup = g_markup_printf_escaped ("<b>%s</b>%s<small>%s</small>",
                                                       name, use_two_lines ? "\n" : "  ", size_text);

    pango_layout_set_markup (layout, markup, -1);
    pango_layout_set_width (layout, MAX (width, 0) * PANGO_SCALE);
    pango_layout_set_ellipsize (layout, PANGO_ELLIPSIZE_END);

    return layout;
}

static int
get_line_height (GtkWidget *widget)
{
    g_autoptr (PangoLayout) layout = gtk_widget_create_pango_layout (widget, "X");
    int height;

    pango_layout_get_pixel_size (layout, NULL, &height);

    return height;
}

static void
layout_tiles (NautilusTreemap *self)
{
    NautilusDiskUsageView *view = self->view;
    GtkWidget *widget = GTK_WIDGET (self);
    int header_height = get_line_height (widget) + TILE_PADDING;
    g_autofree double *sizes = NULL;
    g_autofree graphene_rect_t *rects = NULL;

    if (view == NULL || view->tiles->len == 0)
    {
        return;
    }

    sizes = g_new (double, view->tiles->len);
    rects = g_new (graphene_rect_t, view->tiles->len);
    for (guint i = 0; i < view->tiles->len; i++)
    {
        Tile *tile = g_ptr_array_index (view->tiles, i);

        sizes[i] = tile->node->size;
    }

    nautilus_treemap_layout (sizes, view->tiles->len,
                             &GRAPHENE_RECT_INIT (0, 0,
                                                  gtk_widget_get_width (widget),
                                                  gtk_widget_get_height (widget)),
                             rects);

    for (guint i = 0; i < view->tiles->len; i++)
    {
        Tile *tile = g_ptr_array_index (view->tiles, i);
        GPtrArray *children = tile->node->children;
        g_autofree double *child_sizes = NULL;
        graphene_rect_t inner;
        double children_size = 0;

        tile->rect = rects[i];
        tile->from_rect = rects[i];
        g_clear_pointer (&tile->child_rects, g_free);

        inner = GRAPHENE_RECT_INIT (tile->rect.origin.x + TILE_PADDING,
                                    tile->rect.origin.y + header_height + TILE_GAP,
                                    tile->rect.size.width - 2 * TILE_PADDING,
                                    tile->rect.size.height - header_height - TILE_PADDING - TILE_GAP);
        if (children == NULL || children->len == 0 || inner.size.width < 24 || inner.size.height < 16)
        {
            continue;
        }

        child_sizes = g_new (double, children->len);
        for (guint j = 0; j < children->len; j++)
        {
            child_sizes[j] = ((NautilusDiskUsageNode *) g_ptr_array_index (children, j))->size;
            children_size += child_sizes[j];
        }
        if (children_size <= 0)
        {
            continue;
        }

        tile->child_rects = g_new (graphene_rect_t, children->len);
        nautilus_treemap_layout (child_sizes, children->len, &inner, tile->child_rects);
    }

    gtk_widget_queue_draw (widget);
}

static void
draw_tile (GtkWidget                 *widget,
           GtkSnapshot               *snapshot,
           const graphene_rect_t     *rect,
           NautilusDiskUsageCategory  category,
           const char                *name,
           guint64                    size,
           int                        line_height,
           gboolean                   has_children,
           const GdkRGBA             *overlay)
{
    GskRoundedRect outline;
    graphene_rect_t inset;
    GdkRGBA border = get_category_color (widget, category);
    GdkRGBA fill = border;
    float gap = MIN (TILE_GAP / 2.0, MIN (rect->size.width, rect->size.height) / 4);

    graphene_rect_inset_r (rect, gap, gap, &inset);
    gsk_rounded_rect_init_from_rect (&outline, &inset, MIN (TILE_RADIUS, MIN (inset.size.width, inset.size.height) / 2));
    fill.alpha *= category == NAUTILUS_DISK_USAGE_FOLDER ? 0.15 : 0.35;

    gtk_snapshot_push_rounded_clip (snapshot, &outline);
    gtk_snapshot_append_color (snapshot, &fill, &inset);
    if (overlay != NULL)
    {
        gtk_snapshot_append_color (snapshot, overlay, &inset);
    }
    gtk_snapshot_pop (snapshot);
    gtk_snapshot_append_border (snapshot, &outline,
                                (float[4]) { 1, 1, 1, 1 },
                                (GdkRGBA[4]) { border, border, border, border });

    if (inset.size.width >= 36 && inset.size.height >= line_height + TILE_PADDING / 2)
    {
        g_autoptr (PangoLayout) layout = create_tile_layout (widget, name, size,
                                                             inset.size.width - 2 * TILE_PADDING,
                                                             !has_children &&
                                                             inset.size.height >= 2 * line_height + TILE_PADDING);
        GdkRGBA text_color;

        gtk_widget_get_color (widget, &text_color);
        gtk_snapshot_save (snapshot);
        gtk_snapshot_translate (snapshot,
                                &GRAPHENE_POINT_INIT (inset.origin.x + TILE_PADDING,
                                                      inset.origin.y + TILE_PADDING / 2));
        gtk_snapshot_append_layout (snapshot, layout, &text_color);
        gtk_snapshot_restore (snapshot);
    }
}

static void
nautilus_treemap_snapshot (GtkWidget   *widget,
                           GtkSnapshot *snapshot)
{
    NautilusTreemap *self = NAUTILUS_TREEMAP (widget);
    NautilusDiskUsageView *view = self->view;
    int line_height;
    GdkRGBA accent;
    GdkRGBA selection_color;

    if (view == NULL || get_selection_model (view) == NULL)
    {
        return;
    }

    line_height = get_line_height (widget);
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    if (!gtk_style_context_lookup_color (gtk_widget_get_style_context (widget), "accent_color", &accent))
    {
        gtk_widget_get_color (widget, &accent);
    }
    G_GNUC_END_IGNORE_DEPRECATIONS
    selection_color = accent;
    selection_color.alpha = 0.2;

    for (guint i = 0; i < view->tiles->len; i++)
    {
        Tile *tile = g_ptr_array_index (view->tiles, i);
        gboolean is_selected;
        gboolean is_cursor;
        gboolean is_fading_in = tile->is_new && self->progress < 1;
        graphene_rect_t rect;

        if (!is_tile_visible (tile))
        {
            continue;
        }

        get_drawn_rect (self, tile, &rect);
        if (is_fading_in)
        {
            gtk_snapshot_push_opacity (snapshot, self->progress);
        }

        is_selected = is_tile_selected (view, tile);

        /* The selection color goes below the children, to not change theirs. */
        draw_tile (widget, snapshot, &rect, tile->node->category, tile->name, tile->node->size,
                   line_height, tile->child_rects != NULL, is_selected ? &selection_color : NULL);

        for (guint j = 0; tile->child_rects != NULL && j < tile->node->children->len; j++)
        {
            NautilusDiskUsageNode *child = g_ptr_array_index (tile->node->children, j);
            graphene_rect_t child_rect;

            if (tile->child_rects[j].size.width >= MIN_VISIBLE_SIZE &&
                tile->child_rects[j].size.height >= MIN_VISIBLE_SIZE)
            {
                get_drawn_child_rect (&tile->rect, &rect, &tile->child_rects[j], &child_rect);
                draw_tile (widget, snapshot, &child_rect, child->category,
                           child->name, child->size, line_height, FALSE, NULL);
            }
        }

        is_cursor = tile->item != NULL && tile->item == self->cursor && gtk_widget_has_visible_focus (widget);
        if (is_selected || is_cursor)
        {
            GskRoundedRect outline;
            graphene_rect_t inset;

            graphene_rect_inset_r (&rect, TILE_GAP / 2, TILE_GAP / 2, &inset);
            gsk_rounded_rect_init_from_rect (&outline, &inset, TILE_RADIUS);
            gtk_snapshot_append_border (snapshot, &outline,
                                        (float[4]) { 2, 2, 2, 2 },
                                        (GdkRGBA[4]) { accent, accent, accent, accent });
        }

        if (is_fading_in)
        {
            gtk_snapshot_pop (snapshot);
        }
    }
}

static void
nautilus_treemap_measure (GtkWidget      *widget,
                          GtkOrientation  orientation,
                          int             for_size,
                          int            *minimum,
                          int            *natural,
                          int            *minimum_baseline,
                          int            *natural_baseline)
{
    *minimum = *natural = 120;
}

static void
nautilus_treemap_size_allocate (GtkWidget *widget,
                                int        width,
                                int        height,
                                int        baseline)
{
    NautilusTreemap *self = NAUTILUS_TREEMAP (widget);
    Tile *tile;

    /* Follow changes of size without delay. */
    adw_animation_pause (self->animation);
    self->progress = 1;
    layout_tiles (self);

    tile = self->view != NULL ? find_tile_for_item (self->view, self->cursor) : NULL;
    if (tile != NULL)
    {
        self->anchor_rect = tile->rect;
    }
    /* The anchor asks for no space, so it can be allocated any size. */
    gtk_widget_size_allocate (self->anchor,
                              &(GtkAllocation)
                              {
                                  self->anchor_rect.origin.x, self->anchor_rect.origin.y,
                                  MAX (self->anchor_rect.size.width, 1), MAX (self->anchor_rect.size.height, 1)
                              },
                              -1);
}

static void
set_cursor_tile (NautilusTreemap *self,
                 Tile            *tile)
{
    if (tile == NULL || tile->item == NULL)
    {
        return;
    }

    if (self->cursor != NULL && self->cursor != tile->item &&
        nautilus_view_item_get_item_ui (self->cursor) == gtk_widget_get_first_child (self->anchor))
    {
        nautilus_view_item_set_item_ui (self->cursor, NULL);
    }
    g_set_object (&self->cursor, tile->item);
    nautilus_view_item_set_item_ui (tile->item, gtk_widget_get_first_child (self->anchor));

    self->anchor_rect = tile->rect;
    gtk_widget_size_allocate (self->anchor,
                              &(GtkAllocation)
                              {
                                  tile->rect.origin.x, tile->rect.origin.y,
                                  MAX (tile->rect.size.width, 1), MAX (tile->rect.size.height, 1)
                              },
                              -1);

    {
        g_autofree char *size_text = g_format_size (tile->node->size);
        /* Translators: the name and the size of a file, for screen readers. */
        g_autofree char *description = g_strdup_printf (_("%s, %s"), tile->name, size_text);

        gtk_accessible_update_property (GTK_ACCESSIBLE (self),
                                        GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description,
                                        -1);
    }

    gtk_widget_queue_draw (GTK_WIDGET (self));
}

static void
select_tile (NautilusTreemap *self,
             Tile            *tile,
             gboolean         toggle)
{
    guint position = get_tile_position (self->view, tile);
    GtkSelectionModel *model = get_selection_model (self->view);

    if (position == GTK_INVALID_LIST_POSITION)
    {
        return;
    }

    if (toggle && gtk_selection_model_is_selected (model, position))
    {
        gtk_selection_model_unselect_item (model, position);
    }
    else
    {
        gtk_selection_model_select_item (model, position, !toggle);
    }
    set_cursor_tile (self, tile);
}

/* Moves to the closest tile in the given direction. */
static void
move_cursor (NautilusTreemap  *self,
             GtkDirectionType  direction)
{
    Tile *current = find_tile_for_item (self->view, self->cursor);
    Tile *closest = NULL;
    double closest_distance = G_MAXDOUBLE;
    graphene_point_t from;

    if (current != NULL)
    {
        graphene_rect_get_center (&current->rect, &from);
    }

    for (guint i = 0; i < self->view->tiles->len; i++)
    {
        Tile *tile = g_ptr_array_index (self->view->tiles, i);
        graphene_rect_t *rect = &tile->rect;
        double forward;
        double sideways;

        if (tile == current || tile->item == NULL || !is_tile_visible (tile))
        {
            continue;
        }

        if (current == NULL)
        {
            closest = tile;
            break;
        }

        switch (direction)
        {
            case GTK_DIR_LEFT:
            {
                forward = current->rect.origin.x - (rect->origin.x + rect->size.width);
            }
            break;

            case GTK_DIR_RIGHT:
            {
                forward = rect->origin.x - (current->rect.origin.x + current->rect.size.width);
            }
            break;

            case GTK_DIR_UP:
            {
                forward = current->rect.origin.y - (rect->origin.y + rect->size.height);
            }
            break;

            default:
            {
                forward = rect->origin.y - (current->rect.origin.y + current->rect.size.height);
            }
        }

        if (direction == GTK_DIR_LEFT || direction == GTK_DIR_RIGHT)
        {
            sideways = fabs (from.y - CLAMP (from.y, rect->origin.y, rect->origin.y + rect->size.height));
        }
        else
        {
            sideways = fabs (from.x - CLAMP (from.x, rect->origin.x, rect->origin.x + rect->size.width));
        }

        /* Allow for rounding errors between neighbors. */
        if (forward > -0.5 && forward + 2 * sideways < closest_distance)
        {
            closest = tile;
            closest_distance = forward + 2 * sideways;
        }
    }

    if (closest != NULL)
    {
        select_tile (self, closest, FALSE);
    }
}

static gboolean
on_key_pressed (GtkEventControllerKey *controller,
                guint                  keyval,
                guint                  keycode,
                GdkModifierType        state,
                NautilusTreemap       *self)
{
    if ((state & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SHIFT_MASK | GDK_SUPER_MASK)) != 0)
    {
        return GDK_EVENT_PROPAGATE;
    }

    switch (keyval)
    {
        case GDK_KEY_Left:
        case GDK_KEY_KP_Left:
        {
            move_cursor (self, GTK_DIR_LEFT);
        }
        break;

        case GDK_KEY_Right:
        case GDK_KEY_KP_Right:
        {
            move_cursor (self, GTK_DIR_RIGHT);
        }
        break;

        case GDK_KEY_Up:
        case GDK_KEY_KP_Up:
        {
            move_cursor (self, GTK_DIR_UP);
        }
        break;

        case GDK_KEY_Down:
        case GDK_KEY_KP_Down:
        {
            move_cursor (self, GTK_DIR_DOWN);
        }
        break;

        case GDK_KEY_Return:
        case GDK_KEY_KP_Enter:
        case GDK_KEY_ISO_Enter:
        {
            nautilus_list_base_activate_selection (NAUTILUS_LIST_BASE (self->view), FALSE);
        }
        break;

        default:
        {
            return GDK_EVENT_PROPAGATE;
        }
    }

    return GDK_EVENT_STOP;
}

static gboolean
is_single_click_mode (void)
{
    return g_settings_get_enum (nautilus_preferences,
                                NAUTILUS_PREFERENCES_CLICK_POLICY) == NAUTILUS_CLICK_POLICY_SINGLE;
}

static void
on_pressed (GtkGestureClick *gesture,
            int              n_press,
            double           x,
            double           y,
            NautilusTreemap *self)
{
    guint button = gtk_gesture_single_get_current_button (GTK_GESTURE_SINGLE (gesture));
    GdkModifierType state = gtk_event_controller_get_current_event_state (GTK_EVENT_CONTROLLER (gesture));
    gboolean is_toggle = (state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) != 0;
    Tile *tile = find_tile_at (self->view, x, y);
    guint position = tile != NULL ? get_tile_position (self->view, tile) : GTK_INVALID_LIST_POSITION;

    gtk_widget_grab_focus (GTK_WIDGET (self));

    if (position == GTK_INVALID_LIST_POSITION)
    {
        /* Let it be handled as a click on the background. */
        gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_DENIED);
        return;
    }

    gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_CLAIMED);

    if (button == GDK_BUTTON_PRIMARY)
    {
        if (n_press == 1)
        {
            select_tile (self, tile, is_toggle);
        }
        else if (n_press == 2 && !is_toggle && !is_single_click_mode ())
        {
            nautilus_list_base_activate_selection (NAUTILUS_LIST_BASE (self->view), FALSE);
        }
    }
    else if (n_press == 1 && (button == GDK_BUTTON_MIDDLE || button == GDK_BUTTON_SECONDARY))
    {
        if (!gtk_selection_model_is_selected (get_selection_model (self->view), position))
        {
            select_tile (self, tile, FALSE);
        }
        set_cursor_tile (self, tile);

        if (button == GDK_BUTTON_MIDDLE)
        {
            nautilus_list_base_activate_selection (NAUTILUS_LIST_BASE (self->view), TRUE);
        }
        else
        {
            g_signal_emit_by_name (self->view, "popup-selection-context-menu", x, y, self);
        }
    }
}

static void
on_released (GtkGestureClick *gesture,
             int              n_press,
             double           x,
             double           y,
             NautilusTreemap *self)
{
    guint button = gtk_gesture_single_get_current_button (GTK_GESTURE_SINGLE (gesture));
    GdkModifierType state = gtk_event_controller_get_current_event_state (GTK_EVENT_CONTROLLER (gesture));
    Tile *tile = find_tile_at (self->view, x, y);

    if (button == GDK_BUTTON_PRIMARY && n_press == 1 && is_single_click_mode () &&
        (state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) == 0 &&
        tile != NULL && is_tile_selected (self->view, tile))
    {
        nautilus_list_base_activate_selection (NAUTILUS_LIST_BASE (self->view), FALSE);
    }
}

static gboolean
nautilus_treemap_query_tooltip (GtkWidget  *widget,
                                int         x,
                                int         y,
                                gboolean    keyboard_tooltip,
                                GtkTooltip *tooltip)
{
    NautilusTreemap *self = NAUTILUS_TREEMAP (widget);
    Tile *tile;
    NautilusDiskUsageNode *node;
    g_autofree char *name = NULL;
    g_autofree char *size_text = NULL;
    g_autofree char *text = NULL;
    graphene_rect_t rect;

    if (self->view == NULL)
    {
        return FALSE;
    }

    tile = keyboard_tooltip ?
           find_tile_for_item (self->view, self->cursor) :
           find_tile_at (self->view, x, y);
    if (tile == NULL)
    {
        return FALSE;
    }

    node = tile->node;
    name = g_strdup (tile->name);
    rect = tile->rect;

    for (guint i = 0; !keyboard_tooltip && tile->child_rects != NULL && i < node->children->len; i++)
    {
        if (graphene_rect_contains_point (&tile->child_rects[i], &GRAPHENE_POINT_INIT (x, y)))
        {
            rect = tile->child_rects[i];
            node = g_ptr_array_index (tile->node->children, i);
            g_free (name);
            name = g_strdup_printf ("%s / %s", tile->name, node->name);
            break;
        }
    }

    size_text = g_format_size (node->size);
    /* Translators: the first %s is a file name, then its size, how much of the
     * total size that is, and the type of file. */
    text = g_strdup_printf (_("%s\n%s (%.1f%%) — %s"),
                            name, size_text,
                            self->view->total_size > 0 ? 100.0 * node->size / self->view->total_size : 0,
                            get_category_name (node->category));
    if (node->is_incomplete)
    {
        g_autofree char *complete_text = g_steal_pointer (&text);

        text = g_strconcat (complete_text, "\n", _("Some of the contents could not be read"), NULL);
    }

    gtk_tooltip_set_text (tooltip, text);
    gtk_tooltip_set_tip_area (tooltip,
                              &(GdkRectangle)
                              {
                                  rect.origin.x, rect.origin.y, rect.size.width, rect.size.height
                              });

    return TRUE;
}

static void
nautilus_treemap_dispose (GObject *object)
{
    NautilusTreemap *self = NAUTILUS_TREEMAP (object);

    if (self->animation != NULL)
    {
        adw_animation_pause (self->animation);
        g_clear_object (&self->animation);
    }
    g_clear_object (&self->cursor);
    g_clear_pointer (&self->anchor, gtk_widget_unparent);

    G_OBJECT_CLASS (nautilus_treemap_parent_class)->dispose (object);
}

static void
nautilus_treemap_class_init (NautilusTreemapClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

    object_class->dispose = nautilus_treemap_dispose;

    widget_class->measure = nautilus_treemap_measure;
    widget_class->query_tooltip = nautilus_treemap_query_tooltip;
    widget_class->size_allocate = nautilus_treemap_size_allocate;
    widget_class->snapshot = nautilus_treemap_snapshot;

    gtk_widget_class_set_css_name (widget_class, "treemap");
    gtk_widget_class_set_accessible_role (widget_class, GTK_ACCESSIBLE_ROLE_IMG);
}

static void
nautilus_treemap_init (NautilusTreemap *self)
{
    GtkEventController *controller;

    gtk_widget_set_focusable (GTK_WIDGET (self), TRUE);
    gtk_widget_set_has_tooltip (GTK_WIDGET (self), TRUE);
    gtk_widget_set_overflow (GTK_WIDGET (self), GTK_OVERFLOW_HIDDEN);
    gtk_accessible_update_property (GTK_ACCESSIBLE (self),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, _("Disk usage"),
                                    -1);

    self->progress = 1;
    self->animation = adw_timed_animation_new (GTK_WIDGET (self), 0, 1, 320,
                                               adw_callback_animation_target_new (on_animation_value, self, NULL));

    self->anchor = adw_bin_new ();
    adw_bin_set_child (ADW_BIN (self->anchor), adw_bin_new ());
    gtk_widget_set_can_target (self->anchor, FALSE);
    gtk_widget_set_parent (self->anchor, GTK_WIDGET (self));

    controller = GTK_EVENT_CONTROLLER (gtk_gesture_click_new ());
    gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (controller), 0);
    g_signal_connect (controller, "pressed", G_CALLBACK (on_pressed), self);
    g_signal_connect (controller, "released", G_CALLBACK (on_released), self);
    gtk_widget_add_controller (GTK_WIDGET (self), controller);

    controller = gtk_event_controller_key_new ();
    g_signal_connect (controller, "key-pressed", G_CALLBACK (on_key_pressed), self);
    gtk_widget_add_controller (GTK_WIDGET (self), controller);

    g_signal_connect_object (adw_style_manager_get_default (), "notify::dark",
                             G_CALLBACK (gtk_widget_queue_draw), self, G_CONNECT_SWAPPED);
}

/*
 * View
 */

static int
compare_tiles (gconstpointer a,
               gconstpointer b)
{
    const Tile *tile_a = *(Tile * const *) a;
    const Tile *tile_b = *(Tile * const *) b;

    if (tile_a->node->size != tile_b->node->size)
    {
        return tile_a->node->size < tile_b->node->size ? 1 : -1;
    }

    return g_strcmp0 (tile_a->name, tile_b->name);
}

static void
unref_item (gpointer item)
{
    g_clear_object (&item);
}

/* Removes the tiles, remembering where they were to animate the next ones. */
static void
clear_tiles (NautilusDiskUsageView *self)
{
    if (self->tiles->len == 0)
    {
        return;
    }

    g_hash_table_remove_all (self->previous_rects);
    for (guint i = 0; self->treemap != NULL && i < self->tiles->len; i++)
    {
        Tile *tile = g_ptr_array_index (self->tiles, i);
        graphene_rect_t *rect = g_new (graphene_rect_t, 1);

        get_drawn_rect (self->treemap, tile, rect);
        g_hash_table_insert (self->previous_rects,
                             tile->item != NULL ? g_object_ref (tile->item) : NULL,
                             rect);
    }
    g_ptr_array_set_size (self->tiles, 0);
}

static void
add_tile (NautilusDiskUsageView *self,
          NautilusViewItem      *item,
          guint                  position,
          NautilusDiskUsageNode *node,
          const char            *name)
{
    Tile *tile = g_new0 (Tile, 1);

    tile->item = item != NULL ? g_object_ref (item) : NULL;
    tile->position = position;
    tile->node = node;
    tile->name = name;

    g_ptr_array_add (self->tiles, tile);
    self->total_size += node->size;
}

static void
update_summary (NautilusDiskUsageView *self)
{
    g_autofree char *size_text = g_format_size (self->total_size);
    g_autofree char *text = NULL;
    gboolean is_measuring = self->cancellable != NULL;

    if (is_measuring && self->n_pending > 0)
    {
        /* Translators: %s is the disk space measured until now. */
        text = g_strdup_printf (ngettext ("Measuring… %s, %u item left",
                                          "Measuring… %s, %u items left",
                                          self->n_pending),
                                size_text, self->n_pending);
    }
    else if (is_measuring)
    {
        text = g_strdup_printf (_("Measuring… %s"), size_text);
    }
    else if (self->has_unmeasured_folders)
    {
        /* Translators: %s is the disk space taken by the files. */
        text = g_strdup_printf (_("%s in files. Folders are only measured on this computer."), size_text);
    }
    else
    {
        /* Translators: %s is the disk space taken by the files. */
        text = g_strdup_printf (_("%s used on disk"), size_text);
    }

    gtk_label_set_text (GTK_LABEL (self->summary_label), text);
    gtk_widget_set_visible (self->spinner, is_measuring);
    gtk_spinner_set_spinning (GTK_SPINNER (self->spinner), is_measuring);
}

static void
on_node_measured (const char            *path,
                  NautilusDiskUsageNode *node,
                  gpointer               user_data)
{
    NautilusDiskUsageView *self = NAUTILUS_DISK_USAGE_VIEW (user_data);

    if (path == NULL)
    {
        /* Not expected to be there already, but the tiles would reference it. */
        clear_tiles (self);
        g_clear_pointer (&self->others, nautilus_disk_usage_node_free);
        self->others = node;
    }
    else
    {
        g_autofree char *uri = g_filename_to_uri (path, NULL, NULL);

        if (g_hash_table_contains (self->nodes, uri))
        {
            clear_tiles (self);
        }
        g_hash_table_insert (self->nodes, g_steal_pointer (&uri), node);
        self->n_pending -= MIN (self->n_pending, 1);
    }

    schedule_refresh (self);
}

static void
on_scan_finished (GObject      *source_object,
                  GAsyncResult *result,
                  gpointer      user_data)
{
    NautilusDiskUsageView *self;

    if (!nautilus_disk_usage_scan_finish (result, NULL))
    {
        /* Cancelled. The view may be gone, or measuring something else. */
        return;
    }

    self = NAUTILUS_DISK_USAGE_VIEW (user_data);
    g_clear_object (&self->cancellable);

    /* Draw the last results, and check if there is anything new to measure. */
    schedule_refresh (self);
}

static void
start_scan (NautilusDiskUsageView *self,
            GPtrArray             *paths,
            GPtrArray             *known_paths)
{
    self->cancellable = g_cancellable_new ();
    self->n_pending = paths->len;
    nautilus_disk_usage_scan_async (paths,
                                    known_paths != NULL ? self->directory_path : NULL,
                                    known_paths,
                                    self->cancellable,
                                    on_node_measured,
                                    on_scan_finished,
                                    self);
}

static void
refresh (gpointer user_data)
{
    NautilusDiskUsageView *self = NAUTILUS_DISK_USAGE_VIEW (user_data);
    GtkWidget *files_view = gtk_widget_get_ancestor (GTK_WIDGET (self), NAUTILUS_TYPE_VIEW);
    GListModel *model = G_LIST_MODEL (get_selection_model (self));
    g_autoptr (GPtrArray) known_paths = g_ptr_array_new_with_free_func (g_free);
    g_autoptr (GPtrArray) unmeasured_paths = g_ptr_array_new_with_free_func (g_free);
    gboolean is_loading = files_view == NULL || nautilus_view_is_loading (NAUTILUS_VIEW (files_view));
    guint n_items = model != NULL ? g_list_model_get_n_items (model) : 0;

    self->refresh_id = 0;
    self->total_size = 0;
    self->has_unmeasured_folders = FALSE;
    clear_tiles (self);

    for (guint i = 0; i < n_items; i++)
    {
        g_autoptr (GtkTreeListRow) row = g_list_model_get_item (model, i);
        g_autoptr (NautilusViewItem) item = NAUTILUS_VIEW_ITEM (gtk_tree_list_row_get_item (row));
        NautilusFile *file = nautilus_view_item_get_file (item);
        g_autoptr (GFile) location = nautilus_file_get_activation_location (file);
        g_autofree char *path = g_file_is_native (location) ? g_file_get_path (location) : NULL;
        g_autofree char *uri = path != NULL ? g_filename_to_uri (path, NULL, NULL) : g_file_get_uri (location);
        NautilusDiskUsageNode *node = g_hash_table_lookup (self->nodes, uri);

        if (path == NULL && nautilus_file_is_directory (file))
        {
            /* Going through all of it could take forever on the network. */
            self->has_unmeasured_folders = TRUE;
            continue;
        }

        if (node == NULL && path == NULL)
        {
            const char *name = nautilus_file_get_display_name (file);

            node = nautilus_disk_usage_node_new (name, nautilus_file_get_size (file),
                                                 nautilus_disk_usage_get_category (name));
            g_hash_table_insert (self->nodes, g_steal_pointer (&uri), node);
        }

        if (node != NULL)
        {
            add_tile (self, item, i, node, nautilus_file_get_display_name (file));
        }
        else
        {
            g_ptr_array_add (unmeasured_paths, g_strdup (path));
        }

        if (path != NULL)
        {
            g_ptr_array_add (known_paths, g_steal_pointer (&path));
        }
    }

    if (self->others != NULL && self->others->size > 0)
    {
        add_tile (self, NULL, GTK_INVALID_LIST_POSITION, self->others, _("Hidden Files"));
    }

    g_ptr_array_sort (self->tiles, compare_tiles);

    if (is_loading)
    {
        /* Wait to know all the files. */
        schedule_refresh (self);
    }
    else if (self->cancellable == NULL)
    {
        gboolean needs_others = self->directory_path != NULL && self->others == NULL;

        if (unmeasured_paths->len > 0 || needs_others)
        {
            start_scan (self, unmeasured_paths, needs_others ? known_paths : NULL);
        }
    }

    update_summary (self);
    layout_tiles (self->treemap);
    animate_tiles (self->treemap);
    gtk_widget_queue_draw (GTK_WIDGET (self->treemap));
}

static void
schedule_refresh (NautilusDiskUsageView *self)
{
    /* Don't restart the timeout, so that results show up while measuring. */
    if (self->refresh_id == 0)
    {
        self->refresh_id = g_timeout_add_once (REFRESH_DELAY_MS, refresh, self);
    }
}

static void
reset (NautilusDiskUsageView *self)
{
    g_cancellable_cancel (self->cancellable);
    g_clear_object (&self->cancellable);
    g_clear_handle_id (&self->refresh_id, g_source_remove);

    clear_tiles (self);
    g_hash_table_remove_all (self->previous_rects);
    g_hash_table_remove_all (self->nodes);
    g_clear_pointer (&self->others, nautilus_disk_usage_node_free);
    self->total_size = 0;
    self->n_pending = 0;
}

static void
on_show_hidden_changed (NautilusDiskUsageView *self)
{
    /* What counts as other files is different now. */
    reset (self);
    schedule_refresh (self);
}

static void
on_model_changed (NautilusDiskUsageView *self)
{
    if (self->connected_model != NULL)
    {
        g_signal_handlers_disconnect_by_data (self->connected_model, self);
    }

    g_set_object (&self->connected_model, nautilus_list_base_get_model (NAUTILUS_LIST_BASE (self)));

    if (self->connected_model != NULL)
    {
        g_signal_connect_object (self->connected_model, "items-changed",
                                 G_CALLBACK (schedule_refresh), self, G_CONNECT_SWAPPED);
        g_signal_connect_object (self->connected_model, "selection-changed",
                                 G_CALLBACK (gtk_widget_queue_draw), self->treemap, G_CONNECT_SWAPPED);
        schedule_refresh (self);
    }
}

static void
real_setup_directory (NautilusListBase  *list_base,
                      NautilusDirectory *directory)
{
    NautilusDiskUsageView *self = NAUTILUS_DISK_USAGE_VIEW (list_base);
    g_autoptr (GFile) location = nautilus_directory_get_location (directory);

    NAUTILUS_LIST_BASE_CLASS (nautilus_disk_usage_view_parent_class)->setup_directory (list_base, directory);

    reset (self);
    g_clear_pointer (&self->directory_path, g_free);
    if (g_file_is_native (location))
    {
        self->directory_path = g_file_get_path (location);
    }
    schedule_refresh (self);
    update_summary (self);
    gtk_widget_queue_draw (GTK_WIDGET (self->treemap));
}

static GtkWidget *
real_get_view_ui (NautilusListBase *list_base)
{
    return GTK_WIDGET (NAUTILUS_DISK_USAGE_VIEW (list_base)->treemap);
}

static void
real_scroll_to (NautilusListBase   *list_base,
                guint               position,
                GtkListScrollFlags  flags,
                GtkScrollInfo      *scroll)
{
    NautilusDiskUsageView *self = NAUTILUS_DISK_USAGE_VIEW (list_base);

    /* Everything is always in view, so there is no need to scroll. */

    if ((flags & GTK_LIST_SCROLL_SELECT) != 0)
    {
        gtk_selection_model_select_item (get_selection_model (self), position, TRUE);
    }

    for (guint i = 0; i < self->tiles->len; i++)
    {
        Tile *tile = g_ptr_array_index (self->tiles, i);

        if (tile->item != NULL && get_tile_position (self, tile) == position)
        {
            set_cursor_tile (self->treemap, tile);
            break;
        }
    }

    g_clear_pointer (&scroll, gtk_scroll_info_unref);
}

static void
real_preview_selection_event (NautilusListBase *list_base,
                              GtkDirectionType  direction)
{
    move_cursor (NAUTILUS_DISK_USAGE_VIEW (list_base)->treemap, direction);
}

static gboolean
nautilus_disk_usage_view_grab_focus (GtkWidget *widget)
{
    return gtk_widget_grab_focus (GTK_WIDGET (NAUTILUS_DISK_USAGE_VIEW (widget)->treemap));
}

static void
draw_swatch (GtkDrawingArea *area,
             cairo_t        *cr,
             int             width,
             int             height,
             gpointer        user_data)
{
    GdkRGBA color = get_category_color (GTK_WIDGET (area), GPOINTER_TO_INT (user_data));

    gdk_cairo_set_source_rgba (cr, &color);
    cairo_rectangle (cr, 0.5, 0.5, width - 1, height - 1);
    cairo_set_line_width (cr, 1);
    cairo_stroke_preserve (cr);
    color.alpha *= 0.35;
    gdk_cairo_set_source_rgba (cr, &color);
    cairo_fill (cr);
}

static GtkWidget *
create_legend (void)
{
    static const NautilusDiskUsageCategory categories[] =
    {
        NAUTILUS_DISK_USAGE_MEDIA,
        NAUTILUS_DISK_USAGE_DOCUMENT,
        NAUTILUS_DISK_USAGE_ARCHIVE,
        NAUTILUS_DISK_USAGE_OTHER,
    };
    GtkWidget *legend = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);

    for (guint i = 0; i < G_N_ELEMENTS (categories); i++)
    {
        GtkWidget *entry = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget *swatch = gtk_drawing_area_new ();
        GtkWidget *label = gtk_label_new (get_category_name (categories[i]));

        gtk_drawing_area_set_content_width (GTK_DRAWING_AREA (swatch), 12);
        gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (swatch), 12);
        gtk_drawing_area_set_draw_func (GTK_DRAWING_AREA (swatch), draw_swatch,
                                        GINT_TO_POINTER (categories[i]), NULL);
        gtk_widget_set_valign (swatch, GTK_ALIGN_CENTER);
        g_signal_connect_object (adw_style_manager_get_default (), "notify::dark",
                                 G_CALLBACK (gtk_widget_queue_draw), swatch, G_CONNECT_SWAPPED);
        gtk_widget_add_css_class (label, "caption");
        gtk_box_append (GTK_BOX (entry), swatch);
        gtk_box_append (GTK_BOX (entry), label);
        gtk_box_append (GTK_BOX (legend), entry);
    }

    return legend;
}

static void
nautilus_disk_usage_view_dispose (GObject *object)
{
    NautilusDiskUsageView *self = NAUTILUS_DISK_USAGE_VIEW (object);

    if (self->connected_model != NULL)
    {
        g_signal_handlers_disconnect_by_data (self->connected_model, self);
        g_clear_object (&self->connected_model);
    }
    reset (self);
    if (self->treemap != NULL)
    {
        self->treemap->view = NULL;
        g_clear_object (&self->treemap);
    }

    G_OBJECT_CLASS (nautilus_disk_usage_view_parent_class)->dispose (object);
}

static void
nautilus_disk_usage_view_finalize (GObject *object)
{
    NautilusDiskUsageView *self = NAUTILUS_DISK_USAGE_VIEW (object);

    g_ptr_array_unref (self->tiles);
    g_hash_table_unref (self->previous_rects);
    g_hash_table_unref (self->nodes);
    g_free (self->directory_path);

    G_OBJECT_CLASS (nautilus_disk_usage_view_parent_class)->finalize (object);
}

static void
nautilus_disk_usage_view_class_init (NautilusDiskUsageViewClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);
    NautilusListBaseClass *list_base_class = NAUTILUS_LIST_BASE_CLASS (klass);
    NautilusSortedListBaseClass *sorted_class = NAUTILUS_SORTED_LIST_BASE_CLASS (klass);

    object_class->dispose = nautilus_disk_usage_view_dispose;
    object_class->finalize = nautilus_disk_usage_view_finalize;

    widget_class->grab_focus = nautilus_disk_usage_view_grab_focus;

    list_base_class->get_view_ui = real_get_view_ui;
    list_base_class->preview_selection_event = real_preview_selection_event;
    list_base_class->scroll_to = real_scroll_to;
    list_base_class->setup_directory = real_setup_directory;

    sorted_class->view_id = NAUTILUS_VIEW_DISK_USAGE_ID;
}

static void
nautilus_disk_usage_view_init (NautilusDiskUsageView *self)
{
    GtkWidget *scrolled_window = nautilus_list_base_get_scrolled_window (NAUTILUS_LIST_BASE (self));
    GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *header = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *legend = create_legend ();

    gtk_widget_add_css_class (GTK_WIDGET (self), "nautilus-disk-usage-view");

    self->tiles = g_ptr_array_new_with_free_func ((GDestroyNotify) tile_free);
    self->previous_rects = g_hash_table_new_full (NULL, NULL, unref_item, g_free);
    self->nodes = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                         (GDestroyNotify) nautilus_disk_usage_node_free);

    self->spinner = gtk_spinner_new ();
    self->summary_label = gtk_label_new (NULL);
    gtk_label_set_ellipsize (GTK_LABEL (self->summary_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign (GTK_LABEL (self->summary_label), 0.0);
    gtk_widget_set_hexpand (self->summary_label, TRUE);
    gtk_widget_add_css_class (header, "disk-usage-header");
    gtk_box_append (GTK_BOX (header), self->spinner);
    gtk_box_append (GTK_BOX (header), self->summary_label);
    gtk_box_append (GTK_BOX (header), legend);

    self->treemap = g_object_ref_sink (g_object_new (NAUTILUS_TYPE_TREEMAP, NULL));
    self->treemap->view = self;
    gtk_widget_set_vexpand (GTK_WIDGET (self->treemap), TRUE);
    gtk_widget_set_hexpand (GTK_WIDGET (self->treemap), TRUE);

    gtk_box_append (GTK_BOX (box), header);
    gtk_box_append (GTK_BOX (box), GTK_WIDGET (self->treemap));
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scrolled_window), box);

    nautilus_list_base_setup_gestures (NAUTILUS_LIST_BASE (self));
    nautilus_list_base_setup_background_longpress (NAUTILUS_LIST_BASE (self), GTK_WIDGET (self->treemap));

    g_signal_connect (self, "notify::model", G_CALLBACK (on_model_changed), NULL);
    g_signal_connect_object (nautilus_preferences, "changed::" NAUTILUS_PREFERENCES_SHOW_HIDDEN_FILES,
                             G_CALLBACK (on_show_hidden_changed), self, G_CONNECT_SWAPPED);
}

NautilusDiskUsageView *
nautilus_disk_usage_view_new (void)
{
    return g_object_new (NAUTILUS_TYPE_DISK_USAGE_VIEW, NULL);
}
