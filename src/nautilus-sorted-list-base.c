/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "nautilus-sorted-list-base.h"

#include "nautilus-enums.h"
#include "nautilus-global-preferences.h"
#include "nautilus-name-cell.h"

/**
 * NautilusSortedListBase:
 *
 * Abstract class with the code shared by the views added by AgentNemo: sorting
 * by a file attribute, and zoom levels made of the same icon sizes as the list
 * view.
 */

typedef struct
{
    GQuark sort_attribute;
    gboolean reversed;
    gboolean directories_first;
    GtkSorter *sorter;

    int zoom_level;
} NautilusSortedListBasePrivate;

G_DEFINE_ABSTRACT_TYPE_WITH_PRIVATE (NautilusSortedListBase, nautilus_sorted_list_base, NAUTILUS_TYPE_LIST_BASE)

#define get_view_item(li) \
        (NAUTILUS_VIEW_ITEM (gtk_tree_list_row_get_item (GTK_TREE_LIST_ROW (gtk_list_item_get_item (li)))))

static const guint icon_sizes[] =
{
    16, 20, 24, 32, 40, 48, 64
};

G_STATIC_ASSERT (G_N_ELEMENTS (icon_sizes) == NAUTILUS_LIST_ZOOM_LEVEL_LARGE + 1);

int
nautilus_sorted_list_base_compare_files (NautilusSortedListBase *self,
                                         NautilusFile           *file_a,
                                         NautilusFile           *file_b)
{
    NautilusSortedListBasePrivate *priv = nautilus_sorted_list_base_get_instance_private (self);

    return nautilus_file_compare_for_sort_by_attribute_q (file_a, file_b,
                                                          priv->sort_attribute,
                                                          priv->directories_first,
                                                          priv->reversed);
}

static int
compare_items (gconstpointer a,
               gconstpointer b,
               gpointer      user_data)
{
    return nautilus_sorted_list_base_compare_files (user_data,
                                                    nautilus_view_item_get_file (NAUTILUS_VIEW_ITEM ((gpointer) a)),
                                                    nautilus_view_item_get_file (NAUTILUS_VIEW_ITEM ((gpointer) b)));
}

static void
update_sort_directories_first (NautilusSortedListBase *self)
{
    NautilusSortedListBasePrivate *priv = nautilus_sorted_list_base_get_instance_private (self);
    NautilusFile *directory_as_file = nautilus_list_base_get_directory_as_file (NAUTILUS_LIST_BASE (self));
    NautilusViewModel *model = nautilus_list_base_get_model (NAUTILUS_LIST_BASE (self));

    priv->directories_first = (directory_as_file == NULL ||
                               !nautilus_file_is_in_search (directory_as_file)) &&
                              g_settings_get_boolean (nautilus_preferences,
                                                      NAUTILUS_PREFERENCES_SORT_DIRECTORIES_FIRST);

    if (model != NULL)
    {
        nautilus_view_model_sort (model);
    }
}

static void
real_setup_directory (NautilusListBase  *list_base,
                      NautilusDirectory *directory)
{
    NAUTILUS_LIST_BASE_CLASS (nautilus_sorted_list_base_parent_class)->setup_directory (list_base, directory);

    update_sort_directories_first (NAUTILUS_SORTED_LIST_BASE (list_base));
}

static GVariant *
real_get_sort_state (NautilusListBase *list_base)
{
    NautilusSortedListBasePrivate *priv =
        nautilus_sorted_list_base_get_instance_private (NAUTILUS_SORTED_LIST_BASE (list_base));

    return g_variant_take_ref (g_variant_new ("(sb)",
                                              g_quark_to_string (priv->sort_attribute),
                                              priv->reversed));
}

static void
real_set_sort_state (NautilusListBase *list_base,
                     GVariant         *value)
{
    NautilusSortedListBase *self = NAUTILUS_SORTED_LIST_BASE (list_base);
    NautilusSortedListBasePrivate *priv = nautilus_sorted_list_base_get_instance_private (self);
    NautilusViewModel *model = nautilus_list_base_get_model (list_base);
    const char *target_name;

    /* Sort state binding should be set after the model is set.*/
    g_return_if_fail (model != NULL);

    g_variant_get (value, "(&sb)", &target_name, &priv->reversed);
    priv->sort_attribute = g_quark_from_string (target_name);

    g_clear_object (&priv->sorter);
    priv->sorter = GTK_SORTER (gtk_custom_sorter_new (compare_items, self, NULL));
    nautilus_view_model_set_sorter (model, priv->sorter);
}

static NautilusViewInfo
real_get_view_info (NautilusListBase *list_base)
{
    NautilusSortedListBaseClass *klass = NAUTILUS_SORTED_LIST_BASE_GET_CLASS (list_base);
    gboolean can_zoom = klass->zoom_level_key != NULL;

    return (NautilusViewInfo)
           {
               .view_id = klass->view_id,
               .zoom_level_min = NAUTILUS_LIST_ZOOM_LEVEL_SMALL,
               .zoom_level_max = can_zoom ? NAUTILUS_LIST_ZOOM_LEVEL_LARGE : NAUTILUS_LIST_ZOOM_LEVEL_SMALL,
               .zoom_level_standard = NAUTILUS_LIST_ZOOM_LEVEL_SMALL,
           };
}

static guint
real_get_icon_size (NautilusListBase *list_base)
{
    NautilusSortedListBasePrivate *priv =
        nautilus_sorted_list_base_get_instance_private (NAUTILUS_SORTED_LIST_BASE (list_base));

    return icon_sizes[priv->zoom_level];
}

static int
real_get_zoom_level (NautilusListBase *list_base)
{
    NautilusSortedListBasePrivate *priv =
        nautilus_sorted_list_base_get_instance_private (NAUTILUS_SORTED_LIST_BASE (list_base));

    return priv->zoom_level;
}

static void
real_set_zoom_level (NautilusListBase *list_base,
                     int               new_level)
{
    NautilusSortedListBasePrivate *priv =
        nautilus_sorted_list_base_get_instance_private (NAUTILUS_SORTED_LIST_BASE (list_base));
    const char *key = NAUTILUS_SORTED_LIST_BASE_GET_CLASS (list_base)->zoom_level_key;
    NautilusViewInfo info = real_get_view_info (list_base);

    g_return_if_fail (new_level >= info.zoom_level_min && new_level <= info.zoom_level_max);

    priv->zoom_level = new_level;

    if (key != NULL && g_settings_get_enum (nautilus_preferences, key) != new_level)
    {
        g_settings_set_enum (nautilus_preferences, key, new_level);
    }

    g_object_notify (G_OBJECT (list_base), "icon-size");
}

static void
setup_name_cell (GtkSignalListItemFactory *factory,
                 GtkListItem              *listitem,
                 gpointer                  user_data)
{
    NautilusListBase *self = NAUTILUS_LIST_BASE (user_data);
    NautilusViewCell *cell = nautilus_name_cell_new (self);
    GtkExpression *expression;

    nautilus_name_cell_limit_width (NAUTILUS_NAME_CELL (cell),
                                    GPOINTER_TO_INT (g_object_get_data (G_OBJECT (factory), "max-width-chars")));
    gtk_list_item_set_child (listitem, GTK_WIDGET (cell));
    setup_cell_common (G_OBJECT (listitem), cell);
    setup_cell_hover (cell);

    g_object_bind_property (self, "icon-size",
                            cell, "icon-size",
                            G_BINDING_SYNC_CREATE);

    /* Use file display name as accessible label. Explaining in pseudo-code:
     * listitem:accessible-name :- listitem:item:item:file:display-name */
    expression = gtk_property_expression_new (GTK_TYPE_LIST_ITEM, NULL, "item");
    expression = gtk_property_expression_new (GTK_TYPE_TREE_LIST_ROW, expression, "item");
    expression = gtk_property_expression_new (NAUTILUS_TYPE_VIEW_ITEM, expression, "file");
    expression = gtk_property_expression_new (NAUTILUS_TYPE_FILE, expression, "display-name");
    gtk_expression_bind (expression, listitem, "accessible-label", listitem);
}

static void
bind_name_cell (GtkSignalListItemFactory *factory,
                GtkListItem              *listitem,
                gpointer                  user_data)
{
    g_autoptr (NautilusViewItem) item = get_view_item (listitem);

    nautilus_view_item_set_item_ui (item, gtk_list_item_get_child (listitem));
}

static void
unbind_name_cell (GtkSignalListItemFactory *factory,
                  GtkListItem              *listitem,
                  gpointer                  user_data)
{
    g_autoptr (NautilusViewItem) item = get_view_item (listitem);

    /* item may be NULL when row has just been destroyed. */
    if (item != NULL)
    {
        nautilus_view_item_set_item_ui (item, NULL);
    }
}

GtkListItemFactory *
nautilus_sorted_list_base_create_name_factory (NautilusSortedListBase *self,
                                               int                     max_width_chars)
{
    GtkListItemFactory *factory = gtk_signal_list_item_factory_new ();

    g_object_set_data (G_OBJECT (factory), "max-width-chars", GINT_TO_POINTER (max_width_chars));
    g_signal_connect (factory, "setup", G_CALLBACK (setup_name_cell), self);
    g_signal_connect (factory, "bind", G_CALLBACK (bind_name_cell), self);
    g_signal_connect (factory, "unbind", G_CALLBACK (unbind_name_cell), self);

    return factory;
}

static void
nautilus_sorted_list_base_constructed (GObject *object)
{
    const char *key = NAUTILUS_SORTED_LIST_BASE_GET_CLASS (object)->zoom_level_key;

    G_OBJECT_CLASS (nautilus_sorted_list_base_parent_class)->constructed (object);

    if (key != NULL)
    {
        nautilus_list_base_set_zoom_level (NAUTILUS_LIST_BASE (object),
                                           CLAMP (g_settings_get_enum (nautilus_preferences, key),
                                                  NAUTILUS_LIST_ZOOM_LEVEL_SMALL,
                                                  NAUTILUS_LIST_ZOOM_LEVEL_LARGE));
    }
}

static void
nautilus_sorted_list_base_dispose (GObject *object)
{
    NautilusSortedListBasePrivate *priv =
        nautilus_sorted_list_base_get_instance_private (NAUTILUS_SORTED_LIST_BASE (object));
    NautilusViewModel *model = nautilus_list_base_get_model (NAUTILUS_LIST_BASE (object));

    /* The model outlives the view, so it must not keep a sorter which
     * references the view. */
    if (model != NULL && priv->sorter != NULL &&
        nautilus_view_model_get_sorter (model) == priv->sorter)
    {
        nautilus_view_model_set_sorter (model, NULL);
    }
    g_clear_object (&priv->sorter);

    G_OBJECT_CLASS (nautilus_sorted_list_base_parent_class)->dispose (object);
}

static void
nautilus_sorted_list_base_class_init (NautilusSortedListBaseClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    NautilusListBaseClass *list_base_class = NAUTILUS_LIST_BASE_CLASS (klass);

    object_class->constructed = nautilus_sorted_list_base_constructed;
    object_class->dispose = nautilus_sorted_list_base_dispose;

    list_base_class->get_icon_size = real_get_icon_size;
    list_base_class->get_sort_state = real_get_sort_state;
    list_base_class->get_view_info = real_get_view_info;
    list_base_class->get_zoom_level = real_get_zoom_level;
    list_base_class->set_sort_state = real_set_sort_state;
    list_base_class->set_zoom_level = real_set_zoom_level;
    list_base_class->setup_directory = real_setup_directory;
}

static void
nautilus_sorted_list_base_init (NautilusSortedListBase *self)
{
    g_signal_connect_object (nautilus_preferences,
                             "changed::" NAUTILUS_PREFERENCES_SORT_DIRECTORIES_FIRST,
                             G_CALLBACK (update_sort_directories_first),
                             self,
                             G_CONNECT_SWAPPED);
}
