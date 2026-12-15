/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "nautilus-transition-bin.h"

#include "nautilus-global-preferences.h"

/* Keep showing the old contents for at most this long while waiting for the new
 * ones. Longer than this would feel like the app doesn't respond. */
#define MAX_WAIT_MS 250

#define CROSSFADE_DURATION_MS 160
#define SLIDE_DURATION_MS 200
#define ZOOM_DURATION_MS 240

#define ZOOM_FACTOR 0.14
#define SLIDE_DISTANCE 32

/**
 * NautilusTransitionBin:
 *
 * Animates changes of its child, or of the contents of its child.
 *
 * Call nautilus_transition_bin_prepare() before the change, which keeps a
 * picture of the old contents on screen, and nautilus_transition_bin_run() when
 * the new contents are ready.
 *
 * Only the drawing is animated. The child has its final size and position from
 * the start, and reacts to input as usual.
 */
struct _NautilusTransitionBin
{
    AdwBin parent_instance;

    NautilusTransition transition;
    GdkPaintable *old_contents;
    gboolean has_origin;
    graphene_point_t origin;

    gboolean is_waiting;
    guint wait_timeout_id;
    AdwAnimation *animation;
    double progress;
};

G_DEFINE_FINAL_TYPE (NautilusTransitionBin, nautilus_transition_bin, ADW_TYPE_BIN)

/* Whether the user wants animations, both in this app and in the system. */
gboolean
nautilus_transitions_enabled (GtkWidget *widget)
{
    return g_settings_get_boolean (nautilus_preferences, NAUTILUS_PREFERENCES_SMOOTH_TRANSITIONS) &&
           adw_get_enable_animations (widget);
}

static void
finish (NautilusTransitionBin *self)
{
    g_clear_handle_id (&self->wait_timeout_id, g_source_remove);
    g_clear_object (&self->old_contents);
    self->is_waiting = FALSE;
    self->has_origin = FALSE;
    self->transition = NAUTILUS_TRANSITION_NONE;
    gtk_widget_queue_draw (GTK_WIDGET (self));
}

static void
on_animation_value (double   value,
                    gpointer user_data)
{
    NautilusTransitionBin *self = NAUTILUS_TRANSITION_BIN (user_data);

    self->progress = value;
    gtk_widget_queue_draw (GTK_WIDGET (self));
}

static void
on_wait_timeout (gpointer user_data)
{
    NautilusTransitionBin *self = NAUTILUS_TRANSITION_BIN (user_data);

    self->wait_timeout_id = 0;
    nautilus_transition_bin_run (self);
}

/**
 * nautilus_transition_bin_prepare:
 *
 * Call this right before changing the contents. If it was called already
 * without running the transition yet, only the type of transition changes.
 */
void
nautilus_transition_bin_prepare (NautilusTransitionBin *self,
                                 NautilusTransition     transition)
{
    GtkWidget *child = adw_bin_get_child (ADW_BIN (self));

    if (self->is_waiting)
    {
        self->transition = transition;
        return;
    }

    /* Cut short any ongoing one */
    adw_animation_reset (self->animation);
    finish (self);

    if (transition == NAUTILUS_TRANSITION_NONE ||
        !nautilus_transitions_enabled (GTK_WIDGET (self)))
    {
        return;
    }

    if (transition != NAUTILUS_TRANSITION_SLIDE_IN)
    {
        g_autoptr (GdkPaintable) paintable = NULL;

        if (child == NULL || !gtk_widget_get_mapped (child))
        {
            return;
        }

        paintable = gtk_widget_paintable_new (child);
        self->old_contents = gdk_paintable_get_current_image (paintable);
    }

    self->transition = transition;
    self->is_waiting = TRUE;
    self->wait_timeout_id = g_timeout_add_once (MAX_WAIT_MS, on_wait_timeout, self);
    gtk_widget_queue_draw (GTK_WIDGET (self));
}

/**
 * nautilus_transition_bin_set_origin:
 * @origin: (nullable): what to zoom into, or %NULL for the center
 */
void
nautilus_transition_bin_set_origin (NautilusTransitionBin *self,
                                    const graphene_rect_t *origin)
{
    self->has_origin = (origin != NULL);
    if (origin != NULL)
    {
        graphene_rect_get_center (origin, &self->origin);
    }
}

/**
 * nautilus_transition_bin_run:
 *
 * Starts the transition which was prepared, if any.
 */
void
nautilus_transition_bin_run (NautilusTransitionBin *self)
{
    guint duration;

    if (!self->is_waiting)
    {
        return;
    }

    g_clear_handle_id (&self->wait_timeout_id, g_source_remove);
    self->is_waiting = FALSE;

    if (self->transition == NAUTILUS_TRANSITION_NONE)
    {
        finish (self);
        return;
    }

    switch (self->transition)
    {
        case NAUTILUS_TRANSITION_ZOOM_IN:
        case NAUTILUS_TRANSITION_ZOOM_OUT:
        {
            duration = ZOOM_DURATION_MS;
        }
        break;

        case NAUTILUS_TRANSITION_SLIDE_IN:
        {
            duration = SLIDE_DURATION_MS;
        }
        break;

        default:
        {
            duration = CROSSFADE_DURATION_MS;
        }
    }

    self->progress = 0;
    adw_timed_animation_set_duration (ADW_TIMED_ANIMATION (self->animation), duration);
    adw_animation_play (self->animation);
}

static void
push_zoom (GtkSnapshot            *snapshot,
           const graphene_point_t *origin,
           double                  scale)
{
    gtk_snapshot_save (snapshot);
    gtk_snapshot_translate (snapshot, origin);
    gtk_snapshot_scale (snapshot, scale, scale);
    gtk_snapshot_translate (snapshot, &GRAPHENE_POINT_INIT (-origin->x, -origin->y));
}

static void
nautilus_transition_bin_snapshot (GtkWidget   *widget,
                                  GtkSnapshot *snapshot)
{
    NautilusTransitionBin *self = NAUTILUS_TRANSITION_BIN (widget);
    GtkWidget *child = adw_bin_get_child (ADW_BIN (self));
    double progress = self->is_waiting ? 0 : self->progress;
    double old_scale = 1;
    double new_scale = 1;
    double offset = 0;
    graphene_point_t origin = GRAPHENE_POINT_INIT (gtk_widget_get_width (widget) / 2.0,
                                                   gtk_widget_get_height (widget) / 2.0);

    if (self->transition == NAUTILUS_TRANSITION_NONE)
    {
        GTK_WIDGET_CLASS (nautilus_transition_bin_parent_class)->snapshot (widget, snapshot);
        return;
    }

    if (self->has_origin)
    {
        origin = self->origin;
    }

    switch (self->transition)
    {
        case NAUTILUS_TRANSITION_ZOOM_IN:
        {
            old_scale = 1 + ZOOM_FACTOR * progress;
            new_scale = 1 - ZOOM_FACTOR * (1 - progress);
        }
        break;

        case NAUTILUS_TRANSITION_ZOOM_OUT:
        {
            old_scale = 1 - ZOOM_FACTOR * progress;
            new_scale = 1 + ZOOM_FACTOR * (1 - progress);
        }
        break;

        case NAUTILUS_TRANSITION_SLIDE_IN:
        {
            offset = -SLIDE_DISTANCE * (1 - progress);
            if (gtk_widget_get_direction (widget) == GTK_TEXT_DIR_RTL)
            {
                offset = -offset;
            }
        }
        break;

        default:
        {
        }
    }

    if (child != NULL && progress > 0)
    {
        push_zoom (snapshot, &origin, new_scale);
        gtk_snapshot_translate (snapshot, &GRAPHENE_POINT_INIT (offset, 0));
        gtk_snapshot_push_opacity (snapshot, progress);
        gtk_widget_snapshot_child (widget, child, snapshot);
        gtk_snapshot_pop (snapshot);
        gtk_snapshot_restore (snapshot);
    }

    if (self->old_contents != NULL && progress < 1)
    {
        push_zoom (snapshot, &origin, old_scale);
        gtk_snapshot_push_opacity (snapshot, 1 - progress);
        gdk_paintable_snapshot (self->old_contents, snapshot,
                                gdk_paintable_get_intrinsic_width (self->old_contents),
                                gdk_paintable_get_intrinsic_height (self->old_contents));
        gtk_snapshot_pop (snapshot);
        gtk_snapshot_restore (snapshot);
    }
}

static void
nautilus_transition_bin_unmap (GtkWidget *widget)
{
    NautilusTransitionBin *self = NAUTILUS_TRANSITION_BIN (widget);

    adw_animation_reset (self->animation);
    finish (self);

    GTK_WIDGET_CLASS (nautilus_transition_bin_parent_class)->unmap (widget);
}

static void
nautilus_transition_bin_dispose (GObject *object)
{
    NautilusTransitionBin *self = NAUTILUS_TRANSITION_BIN (object);

    if (self->animation != NULL)
    {
        adw_animation_reset (self->animation);
        g_clear_object (&self->animation);
    }
    g_clear_handle_id (&self->wait_timeout_id, g_source_remove);
    g_clear_object (&self->old_contents);

    G_OBJECT_CLASS (nautilus_transition_bin_parent_class)->dispose (object);
}

static void
nautilus_transition_bin_class_init (NautilusTransitionBinClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

    object_class->dispose = nautilus_transition_bin_dispose;

    widget_class->snapshot = nautilus_transition_bin_snapshot;
    widget_class->unmap = nautilus_transition_bin_unmap;
}

static void
nautilus_transition_bin_init (NautilusTransitionBin *self)
{
    AdwAnimationTarget *target = adw_callback_animation_target_new (on_animation_value, self, NULL);

    self->animation = adw_timed_animation_new (GTK_WIDGET (self), 0, 1, ZOOM_DURATION_MS, target);
    adw_timed_animation_set_easing (ADW_TIMED_ANIMATION (self->animation), ADW_EASE_OUT_CUBIC);
    g_signal_connect_object (self->animation, "done", G_CALLBACK (finish), self, G_CONNECT_SWAPPED);

    /* Don't draw over the surroundings while zooming. */
    gtk_widget_set_overflow (GTK_WIDGET (self), GTK_OVERFLOW_HIDDEN);
}

NautilusTransitionBin *
nautilus_transition_bin_new (void)
{
    return g_object_new (NAUTILUS_TYPE_TRANSITION_BIN, NULL);
}
