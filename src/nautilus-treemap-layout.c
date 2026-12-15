/*
 * Copyright (C) 2026 The AgentNemo contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "nautilus-treemap-layout.h"

/* The worst aspect ratio in a row of tiles laid along a side of this length. */
static double
get_worst_ratio (double row_area,
                 double largest,
                 double smallest,
                 double side)
{
    double side_squared = side * side;
    double row_squared = row_area * row_area;

    return MAX (side_squared * largest / row_squared,
                row_squared / (side_squared * smallest));
}

/**
 * nautilus_treemap_layout:
 * @sizes: the sizes to represent, in descending order
 * @n_sizes: the length of @sizes and @rects
 * @area: the rectangle to divide
 * @rects: (out caller-allocates): the rectangle for each of the sizes
 *
 * Divides @area in rectangles whose areas are proportional to @sizes, keeping
 * them as close to squares as possible. This is the algorithm from "Squarified
 * Treemaps" (Bruls, Huizing and van Wijk, 2000).
 *
 * Sizes of zero get an empty rectangle.
 */
void
nautilus_treemap_layout (const double          *sizes,
                         guint                  n_sizes,
                         const graphene_rect_t *area,
                         graphene_rect_t       *rects)
{
    double x = area->origin.x;
    double y = area->origin.y;
    double width = MAX (area->size.width, 0);
    double height = MAX (area->size.height, 0);
    double total = 0;
    double scale;
    guint i = 0;

    for (guint j = 0; j < n_sizes; j++)
    {
        rects[j] = GRAPHENE_RECT_INIT (x, y, 0, 0);
        total += sizes[j];
    }

    if (total <= 0 || width <= 0 || height <= 0)
    {
        return;
    }

    scale = width * height / total;

    while (i < n_sizes && sizes[i] > 0 && width > 0 && height > 0)
    {
        double side = MIN (width, height);
        double largest = sizes[i] * scale;
        double row_area = largest;
        double ratio = get_worst_ratio (row_area, largest, largest, side);
        double thickness;
        double offset = 0;
        guint end = i + 1;

        /* Add tiles to the row for as long as that improves their shape. */
        while (end < n_sizes && sizes[end] > 0)
        {
            double tile_area = sizes[end] * scale;
            double new_ratio = get_worst_ratio (row_area + tile_area, largest, tile_area, side);

            if (new_ratio > ratio)
            {
                break;
            }
            row_area += tile_area;
            ratio = new_ratio;
            end++;
        }

        thickness = MIN (row_area / side, MAX (width, height));

        for (; i < end; i++)
        {
            double length = side * (sizes[i] * scale) / row_area;

            rects[i] = width >= height ?
                       GRAPHENE_RECT_INIT (x, y + offset, thickness, length) :
                       GRAPHENE_RECT_INIT (x + offset, y, length, thickness);
            offset += length;
        }

        if (width >= height)
        {
            x += thickness;
            width -= thickness;
        }
        else
        {
            y += thickness;
            height -= thickness;
        }
    }
}
