#include <fcntl.h>
#include <glib/gstdio.h>
#include <unistd.h>

#include "nautilus-disk-usage-scanner.h"
#include "nautilus-treemap-layout.h"

static void
test_layout_areas (void)
{
    const double sizes[] = { 600, 600, 400, 300, 200, 200, 100, 0 };
    const double total = 2400;
    const graphene_rect_t area = GRAPHENE_RECT_INIT (10, 20, 600, 400);
    graphene_rect_t rects[G_N_ELEMENTS (sizes)];

    nautilus_treemap_layout (sizes, G_N_ELEMENTS (sizes), &area, rects);

    for (guint i = 0; i < G_N_ELEMENTS (sizes); i++)
    {
        double expected = 600.0 * 400.0 * sizes[i] / total;

        g_assert_cmpfloat_with_epsilon (graphene_rect_get_area (&rects[i]), expected, 1.0);
        if (sizes[i] == 0)
        {
            continue;
        }

        g_assert_cmpfloat (rects[i].origin.x, >=, 10 - 0.01);
        g_assert_cmpfloat (rects[i].origin.y, >=, 20 - 0.01);
        g_assert_cmpfloat (rects[i].origin.x + rects[i].size.width, <=, 610.01);
        g_assert_cmpfloat (rects[i].origin.y + rects[i].size.height, <=, 420.01);

        for (guint j = 0; j < i; j++)
        {
            graphene_rect_t overlap;

            if (graphene_rect_intersection (&rects[i], &rects[j], &overlap))
            {
                g_assert_cmpfloat (graphene_rect_get_area (&overlap), <, 0.5);
            }
        }
    }
}

static void
test_layout_degenerate (void)
{
    const double zeros[] = { 0, 0 };
    const double one[] = { 5 };
    graphene_rect_t rects[2];

    nautilus_treemap_layout (NULL, 0, &GRAPHENE_RECT_INIT (0, 0, 10, 10), NULL);

    nautilus_treemap_layout (zeros, 2, &GRAPHENE_RECT_INIT (0, 0, 10, 10), rects);
    g_assert_cmpfloat (graphene_rect_get_area (&rects[1]), ==, 0);

    nautilus_treemap_layout (one, 1, &GRAPHENE_RECT_INIT (0, 0, 0, 10), rects);
    g_assert_cmpfloat (graphene_rect_get_area (&rects[0]), ==, 0);

    nautilus_treemap_layout (one, 1, &GRAPHENE_RECT_INIT (0, 0, 20, 10), rects);
    g_assert_cmpfloat_with_epsilon (graphene_rect_get_area (&rects[0]), 200, 0.01);
}

typedef struct
{
    GMainLoop *loop;
    GHashTable *nodes;
    NautilusDiskUsageNode *others;
    guint n_callbacks;
} ScanResults;

static void
on_node (const char            *path,
         NautilusDiskUsageNode *node,
         gpointer               user_data)
{
    ScanResults *results = user_data;

    results->n_callbacks++;
    if (path == NULL)
    {
        results->others = node;
    }
    else
    {
        g_hash_table_insert (results->nodes, g_path_get_basename (path), node);
    }
}

static void
on_finished (GObject      *source_object,
             GAsyncResult *result,
             gpointer      user_data)
{
    ScanResults *results = user_data;

    nautilus_disk_usage_scan_finish (result, NULL);
    g_main_loop_quit (results->loop);
}

static void
write_file (const char *directory,
            const char *name,
            gsize       size)
{
    g_autofree char *path = g_build_filename (directory, name, NULL);
    g_autofree char *contents = g_malloc (size);

    /* Not zeros, as some file systems don't allocate these. */
    for (gsize i = 0; i < size; i++)
    {
        contents[i] = g_random_int_range (1, 256);
    }
    g_assert_true (g_file_set_contents (path, contents, size, NULL));
    /* Some file systems allocate the space only when writing to disk. */
    sync ();
}

static void
test_scan (void)
{
    g_autofree char *root = g_dir_make_tmp ("disk-usage-XXXXXX", NULL);
    g_autofree char *folder = g_build_filename (root, "folder", NULL);
    g_autofree char *nested = g_build_filename (folder, "nested", NULL);
    g_autofree char *deep = g_build_filename (nested, "deep", NULL);
    g_autofree char *big = g_build_filename (root, "big.png", NULL);
    g_autofree char *link = g_build_filename (root, "link.png", NULL);
    g_autofree char *loop = g_build_filename (folder, "loop", NULL);
    g_autofree char *hidden = g_build_filename (root, ".hidden", NULL);
    g_autofree char *small = g_build_filename (folder, "small.txt", NULL);
    g_autofree char *inner = g_build_filename (deep, "inner.zip", NULL);
    g_autoptr (GPtrArray) paths = g_ptr_array_new ();
    g_autoptr (GCancellable) cancellable = g_cancellable_new ();
    g_autoptr (GMainLoop) main_loop = g_main_loop_new (NULL, FALSE);
    g_autoptr (GHashTable) nodes = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                                          (GDestroyNotify) nautilus_disk_usage_node_free);
    ScanResults results = { main_loop, nodes, NULL, 0 };
    NautilusDiskUsageNode *node;
    NautilusDiskUsageNode *child;

    g_assert_cmpint (g_mkdir_with_parents (deep, 0700), ==, 0);
    write_file (root, "big.png", 400000);
    write_file (root, ".hidden", 200000);
    write_file (folder, "small.txt", 20000);
    write_file (deep, "inner.zip", 100000);
    g_assert_cmpint (symlink (root, loop), ==, 0);
    g_assert_cmpint (linkat (AT_FDCWD, big, AT_FDCWD, link, 0), ==, 0);

    g_ptr_array_add (paths, big);
    g_ptr_array_add (paths, link);
    g_ptr_array_add (paths, folder);

    nautilus_disk_usage_scan_async (paths, root, paths, cancellable, on_node, on_finished, &results);
    g_main_loop_run (main_loop);

    g_assert_cmpuint (results.n_callbacks, ==, 4);

    node = g_hash_table_lookup (nodes, "big.png");
    g_assert_cmpint (node->category, ==, NAUTILUS_DISK_USAGE_MEDIA);
    g_assert_cmpuint (node->size, >=, 400000);
    g_assert_cmpuint (node->size, <, 600000);

    /* Hard links don't take up space again. */
    node = g_hash_table_lookup (nodes, "link.png");
    g_assert_cmpuint (node->size, ==, 0);

    /* Includes subfolders, doesn't follow the symbolic link to the root. */
    node = g_hash_table_lookup (nodes, "folder");
    g_assert_cmpint (node->category, ==, NAUTILUS_DISK_USAGE_FOLDER);
    g_assert_false (node->is_incomplete);
    g_assert_cmpuint (node->size, >=, 120000);
    g_assert_cmpuint (node->size, <, 300000);
    g_assert_cmpuint (node->children->len, ==, 3);
    child = g_ptr_array_index (node->children, 0);
    g_assert_cmpstr (child->name, ==, "nested");
    g_assert_cmpuint (child->size, >=, 100000);
    child = g_ptr_array_index (node->children, 1);
    g_assert_cmpstr (child->name, ==, "small.txt");
    g_assert_cmpint (child->category, ==, NAUTILUS_DISK_USAGE_DOCUMENT);

    g_assert_nonnull (results.others);
    g_assert_cmpuint (results.others->children->len, ==, 1);
    g_assert_cmpuint (results.others->size, >=, 200000);
    g_assert_cmpuint (results.others->size, <, 400000);
    nautilus_disk_usage_node_free (results.others);

    /* Nothing must be reported after cancelling. */
    results.n_callbacks = 0;
    nautilus_disk_usage_scan_async (paths, NULL, NULL, cancellable, on_node, on_finished, &results);
    g_cancellable_cancel (cancellable);
    g_main_loop_run (main_loop);
    while (g_main_context_iteration (NULL, FALSE))
    {
    }
    g_assert_cmpuint (results.n_callbacks, ==, 0);

    g_unlink (big);
    g_unlink (link);
    g_unlink (hidden);
    g_unlink (loop);
    g_unlink (small);
    g_unlink (inner);
    g_rmdir (deep);
    g_rmdir (nested);
    g_rmdir (folder);
    g_assert_cmpint (g_rmdir (root), ==, 0);
}

int
main (int   argc,
      char *argv[])
{
    g_test_init (&argc, &argv, NULL);

    g_test_add_func ("/treemap-layout/areas", test_layout_areas);
    g_test_add_func ("/treemap-layout/degenerate", test_layout_degenerate);
    g_test_add_func ("/disk-usage-scanner/scan", test_scan);

    return g_test_run ();
}
