/*
 * Copyright (C) 2026 The AgentNemo Developers
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * App-wide text size. The "font-scale" setting (0.7 - 1.6, default 1.0) is
 * applied with a CSS font-size on every window of the app, so file names,
 * the sidebar, header bars, menus and dialogs all follow it. Icon sizes are
 * not affected; those are controlled by the zoom level.
 *
 * Actions (on the application, so they work from any window):
 *   app.font-smaller, app.font-larger, app.font-reset
 */

#include <config.h>

#include <math.h>

#include "nautilus-font-scale.h"
#include "nautilus-global-preferences.h"

#define FONT_SCALE_MIN     0.70
#define FONT_SCALE_MAX     1.60
#define FONT_SCALE_DEFAULT 1.00
#define FONT_SCALE_STEP    0.05

static GtkCssProvider *provider = NULL;
static GSimpleAction *smaller_action = NULL;
static GSimpleAction *larger_action = NULL;
static GSimpleAction *reset_action = NULL;

static double
get_scale (void)
{
    return CLAMP (g_settings_get_double (nautilus_preferences, NAUTILUS_PREFERENCES_FONT_SCALE),
                  FONT_SCALE_MIN, FONT_SCALE_MAX);
}

/* Snap to the 5% grid so repeated steps never accumulate rounding errors. */
static double
snap (double scale)
{
    return CLAMP (round (scale / FONT_SCALE_STEP) * FONT_SCALE_STEP,
                  FONT_SCALE_MIN, FONT_SCALE_MAX);
}

static void
update (void)
{
    double scale = get_scale ();

    if (fabs (scale - FONT_SCALE_DEFAULT) < 0.001)
    {
        gtk_css_provider_load_from_string (provider, "");
    }
    else
    {
        char percent[G_ASCII_DTOSTR_BUF_SIZE];
        g_autofree char *css = NULL;

        /* CSS needs a "." decimal separator regardless of locale. */
        g_ascii_formatd (percent, sizeof (percent), "%.1f", scale * 100.0);
        css = g_strdup_printf ("window { font-size: %s%%; }\n", percent);
        gtk_css_provider_load_from_string (provider, css);
    }

    g_simple_action_set_enabled (smaller_action, scale > FONT_SCALE_MIN + 0.001);
    g_simple_action_set_enabled (larger_action, scale < FONT_SCALE_MAX - 0.001);
    g_simple_action_set_enabled (reset_action, fabs (scale - FONT_SCALE_DEFAULT) >= 0.001);
}

static void
on_settings_changed (GSettings  *settings,
                     const char *key,
                     gpointer    user_data)
{
    if (g_strcmp0 (key, NAUTILUS_PREFERENCES_FONT_SCALE) == 0)
    {
        update ();
    }
}

static void
set_scale (double scale)
{
    g_settings_set_double (nautilus_preferences, NAUTILUS_PREFERENCES_FONT_SCALE, snap (scale));
}

static void
action_font_smaller (GSimpleAction *action,
                     GVariant      *parameter,
                     gpointer       user_data)
{
    set_scale (get_scale () - FONT_SCALE_STEP);
}

static void
action_font_larger (GSimpleAction *action,
                    GVariant      *parameter,
                    gpointer       user_data)
{
    set_scale (get_scale () + FONT_SCALE_STEP);
}

static void
action_font_reset (GSimpleAction *action,
                   GVariant      *parameter,
                   gpointer       user_data)
{
    set_scale (FONT_SCALE_DEFAULT);
}

static GSimpleAction *
add_action (GtkApplication *app,
            const char     *name,
            GCallback       callback)
{
    GSimpleAction *action = g_simple_action_new (name, NULL);

    g_signal_connect (action, "activate", callback, NULL);
    g_action_map_add_action (G_ACTION_MAP (app), G_ACTION (action));

    return action;
}

void
nautilus_font_scale_init (GtkApplication *app)
{
    GdkDisplay *display = gdk_display_get_default ();

    if (provider != NULL || display == NULL)
    {
        return;
    }

    provider = gtk_css_provider_new ();
    gtk_style_context_add_provider_for_display (display,
                                                GTK_STYLE_PROVIDER (provider),
                                                GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);

    smaller_action = add_action (app, "font-smaller", G_CALLBACK (action_font_smaller));
    larger_action = add_action (app, "font-larger", G_CALLBACK (action_font_larger));
    reset_action = add_action (app, "font-reset", G_CALLBACK (action_font_reset));

    g_signal_connect (nautilus_preferences, "changed",
                      G_CALLBACK (on_settings_changed), NULL);
    update ();
}

static gboolean
scale_to_label (GValue   *value,
                GVariant *variant,
                gpointer  user_data)
{
    double scale = g_variant_get_double (variant);

    g_value_take_string (value, g_strdup_printf ("%.0f%%", scale * 100.0));

    return TRUE;
}

void
nautilus_font_scale_bind_reset_button (GtkButton *button)
{
    g_settings_bind_with_mapping (nautilus_preferences, NAUTILUS_PREFERENCES_FONT_SCALE,
                                  button, "label", G_SETTINGS_BIND_GET,
                                  scale_to_label, NULL, NULL, NULL);
}
