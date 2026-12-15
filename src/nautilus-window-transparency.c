/*
 * Copyright (C) 2026 The AgentNemo Developers
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Experimental: background-only transparency for the main windows.
 *
 * Only background colors are made translucent; text, icons and controls stay
 * fully opaque. Dialogs, popovers and menus are unaffected because every
 * rule is scoped to "window.nautilus-window".
 *
 * Layers that paint a background in the main window (libadwaita 1.5 / Yaru):
 *   - the window itself (it carries the .view class, so @view_bg_color)
 *   - the sidebar pane (@sidebar_bg_color)
 *   - the content pane's .view children, e.g. the empty-folder page
 *   - a "raised" top bar when content is scrolled under it
 * Header bars and action bars inside AdwToolbarView are already transparent.
 *
 * To avoid stacking translucent layers (which would make some areas more
 * opaque than others), the window background is cleared and each pane gets
 * one translucent background of its own.
 */

#include <config.h>

#include "nautilus-window-transparency.h"
#include "nautilus-global-preferences.h"

#define MIN_OPACITY 0.30
#define MAX_OPACITY 1.00

static GtkCssProvider *provider = NULL;

static char *
build_css (double opacity)
{
    char alpha[G_ASCII_DTOSTR_BUF_SIZE];

    /* CSS needs a "." decimal separator regardless of locale. */
    g_ascii_formatd (alpha, sizeof (alpha), "%.3f", CLAMP (opacity, MIN_OPACITY, MAX_OPACITY));

    return g_strdup_printf (
        "window.nautilus-window.view,\n"
        "window.nautilus-window.view:backdrop {\n"
        "  background-color: transparent;\n"
        "}\n"
        "window.nautilus-window .sidebar-pane {\n"
        "  background-color: alpha(@sidebar_bg_color, %1$s);\n"
        "}\n"
        "window.nautilus-window .sidebar-pane:backdrop {\n"
        "  background-color: alpha(@sidebar_backdrop_color, %1$s);\n"
        "}\n"
        "window.nautilus-window .content-pane {\n"
        "  background-color: alpha(@view_bg_color, %1$s);\n"
        "}\n"
        "window.nautilus-window .content-pane .view {\n"
        "  background-color: transparent;\n"
        "}\n"
        "window.nautilus-window toolbarview > .top-bar.raised {\n"
        "  background-color: alpha(@headerbar_bg_color, %1$s);\n"
        "}\n"
        "window.nautilus-window toolbarview > .top-bar.raised:backdrop {\n"
        "  background-color: alpha(@headerbar_backdrop_color, %1$s);\n"
        "}\n",
        alpha);
}

static void
update_css (void)
{
    gboolean enabled = g_settings_get_boolean (nautilus_preferences,
                                               NAUTILUS_PREFERENCES_TRANSPARENT_BACKGROUND);

    if (enabled)
    {
        double opacity = g_settings_get_double (nautilus_preferences,
                                                NAUTILUS_PREFERENCES_BACKGROUND_OPACITY);
        g_autofree char *css = build_css (opacity);

        gtk_css_provider_load_from_string (provider, css);
    }
    else
    {
        gtk_css_provider_load_from_string (provider, "");
    }
}

static void
on_settings_changed (GSettings  *settings,
                     const char *key,
                     gpointer    user_data)
{
    if (g_strcmp0 (key, NAUTILUS_PREFERENCES_TRANSPARENT_BACKGROUND) == 0 ||
        g_strcmp0 (key, NAUTILUS_PREFERENCES_BACKGROUND_OPACITY) == 0)
    {
        update_css ();
    }
}

void
nautilus_window_transparency_init (void)
{
    GdkDisplay *display = gdk_display_get_default ();

    if (provider != NULL || display == NULL)
    {
        return;
    }

    provider = gtk_css_provider_new ();
    /* Above the application's own style.css. */
    gtk_style_context_add_provider_for_display (display,
                                                GTK_STYLE_PROVIDER (provider),
                                                GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);

    g_signal_connect (nautilus_preferences, "changed",
                      G_CALLBACK (on_settings_changed), NULL);
    update_css ();
}

static char *
format_percent (GtkScale *scale,
                double    value,
                gpointer  user_data)
{
    return g_strdup_printf ("%.0f%%", value * 100.0);
}

void
nautilus_window_transparency_bind_preferences (GtkBuilder *builder)
{
    GObject *switch_row = gtk_builder_get_object (builder, "transparent_background_row");
    GObject *opacity_row = gtk_builder_get_object (builder, "background_opacity_row");
    GObject *scale = gtk_builder_get_object (builder, "background_opacity_scale");

    g_return_if_fail (switch_row != NULL && opacity_row != NULL && scale != NULL);

    gtk_scale_set_format_value_func (GTK_SCALE (scale), format_percent, NULL, NULL);

    g_settings_bind (nautilus_preferences, NAUTILUS_PREFERENCES_TRANSPARENT_BACKGROUND,
                     switch_row, "active", G_SETTINGS_BIND_DEFAULT);
    g_settings_bind (nautilus_preferences, NAUTILUS_PREFERENCES_BACKGROUND_OPACITY,
                     gtk_range_get_adjustment (GTK_RANGE (scale)), "value",
                     G_SETTINGS_BIND_DEFAULT);
    /* The slider only matters while transparency is on. */
    g_object_bind_property (switch_row, "active", opacity_row, "sensitive",
                            G_BINDING_SYNC_CREATE);
}
