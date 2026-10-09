/* vi:set et ai sw=2 sts=2 ts=2: */
/*-
 * Copyright (c) 2006 Benedikt Meurer <benny@xfce.org>.
 * Copyright (c) 2009 Jannis Pohlmann <jannis@xfce.org>.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 2 of the License, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program; if not, write to the Free Software Foundation, Inc., 59 Temple
 * Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifdef HAVE_MEMORY_H
#include <memory.h>
#endif
#ifdef HAVE_STRING_H
#include <string.h>
#endif

#include "thunar/thunar-device-monitor.h"
#include "thunar/thunar-folder.h"
#include "thunar/thunar-gio-extensions.h"
#include "thunar/thunar-io-jobs.h"
#include "thunar/thunar-pango-extensions.h"
#include "thunar/thunar-preferences.h"
#include "thunar/thunar-private.h"
#include "thunar/thunar-tree-model.h"
#include "thunar/thunar-util.h"

#include <libxfce4util/libxfce4util.h>



/* used in order to model expand arrows on folders */
typedef enum
{
  can_expand_unknown,
  can_expand_loading,
  can_expand_yes,
  can_expand_no,
} CanExpand;



/* convenience macros */
#define G_NODE(node) ((GNode *) (node))
#define THUNAR_TREE_MODEL_ITEM(item) ((ThunarTreeModelItem *) (item))
#define G_NODE_HAS_DUMMY(node) (node->children != NULL \
                                && node->children->data == NULL \
                                && node->children->next == NULL)



/* Property identifiers */
enum
{
  PROP_0,
  PROP_SHOW_HIDDEN,
  PROP_CURRENT_DIRECTORY,
  PROP_CASE_SENSITIVE,
};


typedef struct _ThunarTreeModelItem ThunarTreeModelItem;



static void
thunar_tree_model_tree_model_init (GtkTreeModelIface *iface);
static void
thunar_tree_model_finalize (GObject *object);
static void
thunar_tree_model_get_property (GObject    *object,
                                guint       prop_id,
                                GValue     *value,
                                GParamSpec *pspec);
static void
thunar_tree_model_set_property (GObject      *object,
                                guint         prop_id,
                                const GValue *value,
                                GParamSpec   *pspec);
static GtkTreeModelFlags
thunar_tree_model_get_flags (GtkTreeModel *tree_model);
static gint
thunar_tree_model_get_n_columns (GtkTreeModel *tree_model);
static GType
thunar_tree_model_get_column_type (GtkTreeModel *tree_model,
                                   gint          column);
static gboolean
thunar_tree_model_get_iter (GtkTreeModel *tree_model,
                            GtkTreeIter  *iter,
                            GtkTreePath  *path);
static GtkTreePath *
thunar_tree_model_get_path (GtkTreeModel *tree_model,
                            GtkTreeIter  *iter);
static void
thunar_tree_model_get_value (GtkTreeModel *tree_model,
                             GtkTreeIter  *iter,
                             gint          column,
                             GValue       *value);
static gboolean
thunar_tree_model_iter_next (GtkTreeModel *tree_model,
                             GtkTreeIter  *iter);
static gboolean
thunar_tree_model_iter_children (GtkTreeModel *tree_model,
                                 GtkTreeIter  *iter,
                                 GtkTreeIter  *parent);
static gboolean
thunar_tree_model_iter_has_child (GtkTreeModel *tree_model,
                                  GtkTreeIter  *iter);
static gint
thunar_tree_model_iter_n_children (GtkTreeModel *tree_model,
                                   GtkTreeIter  *iter);
static gboolean
thunar_tree_model_iter_nth_child (GtkTreeModel *tree_model,
                                  GtkTreeIter  *iter,
                                  GtkTreeIter  *parent,
                                  gint          n);
static gboolean
thunar_tree_model_iter_parent (GtkTreeModel *tree_model,
                               GtkTreeIter  *iter,
                               GtkTreeIter  *child);
static void
thunar_tree_model_ref_node (GtkTreeModel *tree_model,
                            GtkTreeIter  *iter);
static void
thunar_tree_model_unref_node (GtkTreeModel *tree_model,
                              GtkTreeIter  *iter);
static gint
thunar_tree_model_cmp_array (gconstpointer a,
                             gconstpointer b,
                             gpointer      user_data);
static void
thunar_tree_model_sort (ThunarTreeModel *model,
                        GNode           *node);
static gboolean
thunar_tree_model_cleanup_idle (gpointer user_data);
static void
thunar_tree_model_cleanup_idle_destroy (gpointer user_data);
static void
thunar_tree_model_device_added (ThunarDeviceMonitor *device_monitor,
                                ThunarDevice        *device,
                                ThunarTreeModel     *model);
static void
thunar_tree_model_device_pre_unmount (ThunarDeviceMonitor *device_monitor,
                                      ThunarDevice        *device,
                                      GFile               *root_file,
                                      ThunarTreeModel     *model);
static void
thunar_tree_model_device_removed (ThunarDeviceMonitor *device_monitor,
                                  ThunarDevice        *device,
                                  ThunarTreeModel     *model);
static void
thunar_tree_model_device_changed (ThunarDeviceMonitor *device_monitor,
                                  ThunarDevice        *device,
                                  ThunarTreeModel     *model);
static ThunarTreeModelItem *
thunar_tree_model_item_new_with_file (ThunarTreeModel *model,
                                      ThunarFile      *file) G_GNUC_MALLOC;
static ThunarTreeModelItem *
thunar_tree_model_item_new_with_device (ThunarTreeModel *model,
                                        ThunarDevice    *device) G_GNUC_MALLOC;
static void
thunar_tree_model_item_free (ThunarTreeModelItem *item);
static void
thunar_tree_model_item_reset (ThunarTreeModelItem *item);
static void
thunar_tree_model_item_files_added (ThunarTreeModelItem *item,
                                    GHashTable          *files,
                                    ThunarFolder        *folder);
static void
thunar_tree_model_item_files_removed (ThunarTreeModelItem *item,
                                      GHashTable          *files,
                                      ThunarFolder        *folder);
static void
thunar_tree_model_item_files_changed (ThunarTreeModelItem *item,
                                      GHashTable          *files,
                                      ThunarFolder        *folder);
static gboolean
thunar_tree_model_item_load_idle (gpointer user_data);
static void
thunar_tree_model_item_load_idle_destroy (gpointer user_data);
static void
thunar_tree_model_item_drop_dummy (ThunarTreeModelItem *item,
                                   GParamSpec          *pspec,
                                   ThunarFolder        *folder);
static void
thunar_tree_model_node_insert_dummy (GNode           *parent,
                                     ThunarTreeModel *model);
static void
thunar_tree_model_node_drop_dummy (GNode           *node,
                                   ThunarTreeModel *model);
static gboolean
thunar_tree_model_node_traverse_cleanup (GNode   *node,
                                         gpointer user_data);
static gboolean
thunar_tree_model_node_traverse_changed (GNode   *node,
                                         gpointer user_data);
static gboolean
thunar_tree_model_node_traverse_remove (GNode   *node,
                                        gpointer user_data);
static gboolean
thunar_tree_model_node_traverse_sort (GNode   *node,
                                      gpointer user_data);
static gboolean
thunar_tree_model_node_traverse_free (GNode   *node,
                                      gpointer user_data);
static gboolean
thunar_tree_model_get_case_sensitive (ThunarTreeModel *model);
static void
thunar_tree_model_set_case_sensitive (ThunarTreeModel *model,
                                      gboolean         case_sensitive);
static gboolean
thunar_tree_model_is_file_visible (ThunarTreeModel *model, ThunarFile *file);
static void
thunar_tree_model_node_update_show_hidden_recursive (ThunarTreeModel *model,
                                                     GNode           *node);
static void
thunar_tree_model_set_show_hidden (ThunarTreeModel *model,
                                   gboolean         show_hidden);
static gboolean
thunar_tree_model_remove_child (ThunarTreeModel *model, GNode *parent, GNode *node);



struct _ThunarTreeModelClass
{
  GObjectClass __parent__;
};

struct _ThunarTreeModel
{
  GObject __parent__;

  /* the model stamp is only used when debugging is
   * enabled, to make sure we don't accept iterators
   * generated by another model.
   */
#ifndef NDEBUG
  gint stamp;
#endif

  /* removable devices */
  ThunarDeviceMonitor *device_monitor;

  gboolean sort_case_sensitive;
  gboolean    show_hidden;
  ThunarFile *current_directory;

  GNode *root;
  GNode *file_system;
  GNode *network;

  guint cleanup_idle_id;

  /* Hashtable for quick access to all directories and sub-directories which are managed by this view
   * The key is the corresponding #ThunarFile of the directory, and the value is the #GNode of the directory */
  GHashTable *subdirs;

  /* Separate ThunarJob to do the empty-checks, since doing so involves file IO */
  ThunarJob *check_empty_job;

  /* type: [ThunarFile*, gboolean* (is_empty)] */
  /* The 'is_empty' values of this GHashtable are filled by the 'check_empty_job' */
  /* As such, do not access the GHashTable while the job is running */
  GHashTable *files_for_empty_check;
};

struct _ThunarTreeModelItem
{
  gint             ref_count;
  guint            load_idle_id;
  ThunarFile      *file;
  ThunarFolder    *folder;
  ThunarDevice    *device;
  ThunarTreeModel *model;
  CanExpand        can_expand;

  /* < ThunarFile > */
  GHashTable *hidden_files;
};

typedef struct
{
  gint   offset;
  GNode *node;
} SortTuple;



G_DEFINE_TYPE_WITH_CODE (ThunarTreeModel, thunar_tree_model, G_TYPE_OBJECT,
    G_IMPLEMENT_INTERFACE (GTK_TYPE_TREE_MODEL, thunar_tree_model_tree_model_init))



static void
thunar_tree_model_class_init (ThunarTreeModelClass *klass)
{
  GObjectClass *gobject_class;

  gobject_class = G_OBJECT_CLASS (klass);
  gobject_class->finalize = thunar_tree_model_finalize;
  gobject_class->get_property = thunar_tree_model_get_property;
  gobject_class->set_property = thunar_tree_model_set_property;

  /**
   * ThunarTreeModel:case-sensitive:
   *
   * Whether the sorting of the folder items will be done
   * in a case-sensitive manner.
   **/
  g_object_class_install_property (gobject_class,
                                   PROP_CASE_SENSITIVE,
                                   g_param_spec_boolean ("case-sensitive",
                                                         "case-sensitive",
                                                         "case-sensitive",
                                                         TRUE,
                                                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  /**
   * ThunarTreeModel:show-hidden:
   *
   * Whether hidden files should be shown
   **/
  g_object_class_install_property (gobject_class,
                                   PROP_SHOW_HIDDEN,
                                   g_param_spec_boolean ("show-hidden",
                                                         "show-hidden",
                                                         "show-hidden",
                                                         FALSE,
                                                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  /**
   * ThunarTreeModel:current-directory:
   *
   * The directory which is currently shown in the main view
   **/
  g_object_class_install_property (gobject_class,
                                   PROP_CURRENT_DIRECTORY,
                                   g_param_spec_object ("current-directory",
                                                        "current-directory",
                                                        "current-directory",
                                                        THUNAR_TYPE_FILE,
                                                        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}



static void
thunar_tree_model_tree_model_init (GtkTreeModelIface *iface)
{
  iface->get_flags = thunar_tree_model_get_flags;
  iface->get_n_columns = thunar_tree_model_get_n_columns;
  iface->get_column_type = thunar_tree_model_get_column_type;
  iface->get_iter = thunar_tree_model_get_iter;
  iface->get_path = thunar_tree_model_get_path;
  iface->get_value = thunar_tree_model_get_value;
  iface->iter_next = thunar_tree_model_iter_next;
  iface->iter_children = thunar_tree_model_iter_children;
  iface->iter_has_child = thunar_tree_model_iter_has_child;
  iface->iter_n_children = thunar_tree_model_iter_n_children;
  iface->iter_nth_child = thunar_tree_model_iter_nth_child;
  iface->iter_parent = thunar_tree_model_iter_parent;
  iface->ref_node = thunar_tree_model_ref_node;
  iface->unref_node = thunar_tree_model_unref_node;
}



static void
thunar_tree_model_init (ThunarTreeModel *model)
{
  ThunarTreeModelItem *item;
  ThunarFile          *file;
  GList               *system_paths = NULL;
  GList               *devices;
  GList               *lp;
  GNode               *node;

  /* generate a unique stamp if we're in debug mode */
#ifndef NDEBUG
  model->stamp = g_random_int ();
#endif

  /* initialize the model data */
  model->sort_case_sensitive = TRUE;
  model->cleanup_idle_id = 0;

  /* allocate the "virtual root node" */
  model->root = g_node_new (NULL);

  model->subdirs = g_hash_table_new (g_direct_hash, g_direct_equal);

  /* initialize references to certain toplevel nodes */
  model->file_system = NULL;
  model->network = NULL;

  /* connect to the volume monitor */
  model->device_monitor = thunar_device_monitor_get ();
  g_signal_connect (model->device_monitor, "device-added", G_CALLBACK (thunar_tree_model_device_added), model);
  g_signal_connect (model->device_monitor, "device-pre-unmount", G_CALLBACK (thunar_tree_model_device_pre_unmount), model);
  g_signal_connect (model->device_monitor, "device-removed", G_CALLBACK (thunar_tree_model_device_removed), model);
  g_signal_connect (model->device_monitor, "device-changed", G_CALLBACK (thunar_tree_model_device_changed), model);

  /* append the computer icon if browsing the computer is supported */
  if (thunar_g_vfs_is_uri_scheme_supported ("computer"))
    system_paths = g_list_append (system_paths, thunar_g_file_new_for_computer ());

  /* add the home folder to the system paths */
  system_paths = g_list_append (system_paths, thunar_g_file_new_for_home ());

  if (thunar_g_vfs_is_uri_scheme_supported ("recent"))
    system_paths = g_list_append (system_paths, thunar_g_file_new_for_recent ());

  /* append the trash icon if the trash is supported */
  if (thunar_g_vfs_is_uri_scheme_supported ("trash"))
    system_paths = g_list_append (system_paths, thunar_g_file_new_for_trash ());

  /* append the root file system */
  system_paths = g_list_append (system_paths, thunar_g_file_new_for_root ());

  /* append the network icon if browsing the network is supported */
  if (thunar_g_vfs_is_uri_scheme_supported ("network"))
    system_paths = g_list_append (system_paths, thunar_g_file_new_for_network ());

  /* append the system defined nodes ('Computer', 'Home', 'Trash', 'File System', 'Network') */
  for (lp = system_paths; lp != NULL; lp = lp->next)
    {
      /* determine the file for the path */
      file = thunar_file_get (lp->data, NULL);
      if (G_LIKELY (file != NULL))
        {
          /* create and append the new node */
          item = thunar_tree_model_item_new_with_file (model, file);
          node = g_node_append_data (model->root, item);
          g_hash_table_insert (model->subdirs, file, node);

          /* store reference to the "File System" node */
          if (thunar_file_has_uri_scheme (file, "file") && thunar_file_is_root (file))
            model->file_system = node;

          /* store reference to the "Network" node */
          if (thunar_file_has_uri_scheme (file, "network"))
            model->network = node;

          g_object_unref (G_OBJECT (file));

          /* Only root and home can be expanded */
          if (thunar_file_has_uri_scheme (file, "file"))
            g_node_append_data (node, NULL);
          else
            item->can_expand = can_expand_no;
        }
    }

  g_list_free_full (system_paths, g_object_unref);

  /* setup the initial devices */
  devices = thunar_device_monitor_get_devices (model->device_monitor);
  for (lp = devices; lp != NULL; lp = lp->next)
    {
      thunar_tree_model_device_added (model->device_monitor, lp->data, model);
      g_object_unref (lp->data);
    }
  g_list_free (devices);

  /* Hashtable data type: [ThunarFile*, gboolean*] */
  model->files_for_empty_check = g_hash_table_new_full (g_direct_hash,
                                                        g_direct_equal,
                                                        (GDestroyNotify) g_object_unref,
                                                        g_free);
}



static void
thunar_tree_model_finalize (GObject *object)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (object);

  /* remove the cleanup idle */
  if (model->cleanup_idle_id != 0)
    g_source_remove (model->cleanup_idle_id);

  /* release all resources allocated to the model */
  g_node_traverse (model->root, G_POST_ORDER, G_TRAVERSE_ALL, -1, thunar_tree_model_node_traverse_free, NULL);
  g_node_destroy (model->root);

  /* disconnect from the volume monitor */
  g_signal_handlers_disconnect_by_data (model->device_monitor, model);
  g_object_unref (model->device_monitor);

  g_hash_table_destroy (model->subdirs);

  /* stop check empty job and clear job data */
  if (G_UNLIKELY (model->check_empty_job != NULL))
    {
      g_signal_handlers_disconnect_by_data (model->check_empty_job, model);
      thunar_job_cancel (THUNAR_JOB (model->check_empty_job));
      g_object_unref (model->check_empty_job);
      model->check_empty_job = NULL;
    }

  g_hash_table_destroy (model->files_for_empty_check);

  (*G_OBJECT_CLASS (thunar_tree_model_parent_class)->finalize) (object);
}



static void
thunar_tree_model_get_property (GObject    *object,
                                guint       prop_id,
                                GValue     *value,
                                GParamSpec *pspec)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (object);

  switch (prop_id)
    {
    case PROP_CASE_SENSITIVE:
      g_value_set_boolean (value, thunar_tree_model_get_case_sensitive (model));
      break;

    case PROP_SHOW_HIDDEN:
      g_value_set_boolean (value, model->show_hidden);
      break;

    case PROP_CURRENT_DIRECTORY:
      g_value_set_object (value, model->current_directory);
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}



static void
thunar_tree_model_set_property (GObject      *object,
                                guint         prop_id,
                                const GValue *value,
                                GParamSpec   *pspec)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (object);

  switch (prop_id)
    {
    case PROP_CASE_SENSITIVE:
      thunar_tree_model_set_case_sensitive (model, g_value_get_boolean (value));
      break;

    case PROP_SHOW_HIDDEN:
      thunar_tree_model_set_show_hidden (model, g_value_get_boolean (value));
      break;

    case PROP_CURRENT_DIRECTORY:
      model->current_directory = g_value_get_object (value);

      /* Entering a new directory might require to un-hide some folders which are inside the path to that directory */
      if (model->root != NULL)
        thunar_tree_model_node_update_show_hidden_recursive (model, model->root);

      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}



static GtkTreeModelFlags
thunar_tree_model_get_flags (GtkTreeModel *tree_model)
{
  return GTK_TREE_MODEL_ITERS_PERSIST;
}



static gint
thunar_tree_model_get_n_columns (GtkTreeModel *tree_model)
{
  return THUNAR_TREE_MODEL_N_COLUMNS;
}



static GType
thunar_tree_model_get_column_type (GtkTreeModel *tree_model,
                                   gint          column)
{
  switch (column)
    {
    case THUNAR_TREE_MODEL_COLUMN_FILE:
      return THUNAR_TYPE_FILE;

    case THUNAR_TREE_MODEL_COLUMN_NAME:
      return G_TYPE_STRING;

    case THUNAR_TREE_MODEL_COLUMN_ATTR:
      return PANGO_TYPE_ATTR_LIST;

    case THUNAR_TREE_MODEL_COLUMN_DEVICE:
      return THUNAR_TYPE_DEVICE;

    default:
      _thunar_assert_not_reached ();
      return G_TYPE_INVALID;
    }
}



static gboolean
thunar_tree_model_get_iter (GtkTreeModel *tree_model,
                            GtkTreeIter  *iter,
                            GtkTreePath  *path)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (tree_model);
  GtkTreeIter      parent;
  const gint      *indices;
  gint             depth;
  gint             n;

  _thunar_return_val_if_fail (gtk_tree_path_get_depth (path) > 0, FALSE);

  /* determine the path depth */
  depth = gtk_tree_path_get_depth (path);

  /* determine the path indices */
  indices = gtk_tree_path_get_indices (path);

  /* initialize the parent iterator with the root element */
  GTK_TREE_ITER_INIT (parent, model->stamp, model->root);
  if (!gtk_tree_model_iter_nth_child (tree_model, iter, &parent, indices[0]))
    return FALSE;

  for (n = 1; n < depth; ++n)
    {
      parent = *iter;
      if (!gtk_tree_model_iter_nth_child (tree_model, iter, &parent, indices[n]))
        return FALSE;
    }

  return TRUE;
}



static GtkTreePath *
thunar_tree_model_get_path (GtkTreeModel *tree_model,
                            GtkTreeIter  *iter)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (tree_model);
  GtkTreePath     *path;
  GtkTreeIter      tmp_iter;
  GNode           *tmp_node;
  GNode           *node;
  gint             n;

  _thunar_return_val_if_fail (iter->user_data != NULL, NULL);
  _thunar_return_val_if_fail (iter->stamp == model->stamp, NULL);

  /* determine the node for the iterator */
  node = iter->user_data;

  /* check if the iter refers to the "virtual root node" */
  if (node->parent == NULL && node == model->root)
    return gtk_tree_path_new ();
  else if (G_UNLIKELY (node->parent == NULL))
    return NULL;

  if (node->parent == model->root)
    {
      path = gtk_tree_path_new ();
      tmp_node = g_node_first_child (model->root);
    }
  else
    {
      /* determine the iterator for the parent node */
      GTK_TREE_ITER_INIT (tmp_iter, model->stamp, node->parent);

      /* determine the path for the parent node */
      path = gtk_tree_model_get_path (tree_model, &tmp_iter);

      /* and the node for the parent's children */
      tmp_node = g_node_first_child (node->parent);
    }

  /* check if we have a valid path */
  if (G_LIKELY (path != NULL))
    {
      /* lookup our index in the child list */
      for (n = 0; tmp_node != NULL; ++n, tmp_node = tmp_node->next)
        if (tmp_node == node)
          break;

      /* check if we have found the node */
      if (G_UNLIKELY (tmp_node == NULL))
        {
          gtk_tree_path_free (path);
          return NULL;
        }

      /* append the index to the parent path */
      gtk_tree_path_append_index (path, n);
    }

  return path;
}



static void
thunar_tree_model_get_value (GtkTreeModel *tree_model,
                             GtkTreeIter  *iter,
                             gint          column,
                             GValue       *value)
{
  ThunarTreeModelItem *item;
  ThunarTreeModel     *model = THUNAR_TREE_MODEL (tree_model);
  GNode               *node = iter->user_data;

  _thunar_return_if_fail (iter->user_data != NULL);
  _thunar_return_if_fail (iter->stamp == model->stamp);
  _thunar_return_if_fail (column < THUNAR_TREE_MODEL_N_COLUMNS);

  /* determine the item for the node */
  item = node->data;

  switch (column)
    {
    case THUNAR_TREE_MODEL_COLUMN_FILE:
      g_value_init (value, THUNAR_TYPE_FILE);
      g_value_set_object (value, (item != NULL) ? item->file : NULL);
      break;

    case THUNAR_TREE_MODEL_COLUMN_NAME:
      g_value_init (value, G_TYPE_STRING);
      if (G_LIKELY (item != NULL && item->device != NULL))
        g_value_take_string (value, thunar_device_get_name (item->device));
      else if (G_LIKELY (item != NULL && item->file != NULL))
        g_value_set_static_string (value, thunar_file_get_display_name (item->file));
      else
        g_value_set_static_string (value, _("Loading..."));
      break;

    case THUNAR_TREE_MODEL_COLUMN_ATTR:
      g_value_init (value, PANGO_TYPE_ATTR_LIST);
      if (G_UNLIKELY (node->parent == model->root))
        g_value_set_boxed (value, thunar_pango_attr_list_bold ());
      else if (G_UNLIKELY (item == NULL))
        g_value_set_boxed (value, thunar_pango_attr_list_italic ());
      break;

    case THUNAR_TREE_MODEL_COLUMN_DEVICE:
      g_value_init (value, THUNAR_TYPE_DEVICE);
      g_value_set_object (value, (item != NULL) ? item->device : NULL);
      break;

    default:
      _thunar_assert_not_reached ();
      break;
    }
}



static gboolean
thunar_tree_model_iter_next (GtkTreeModel *tree_model,
                             GtkTreeIter  *iter)
{
  _thunar_return_val_if_fail (iter->stamp == THUNAR_TREE_MODEL (tree_model)->stamp, FALSE);
  _thunar_return_val_if_fail (iter->user_data != NULL, FALSE);

  /* check if we have any further nodes in this row */
  if (g_node_next_sibling (iter->user_data) != NULL)
    {
      iter->user_data = g_node_next_sibling (iter->user_data);
      return TRUE;
    }

  return FALSE;
}



static gboolean
thunar_tree_model_iter_children (GtkTreeModel *tree_model,
                                 GtkTreeIter  *iter,
                                 GtkTreeIter  *parent)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (tree_model);
  GNode           *children;

  _thunar_return_val_if_fail (parent == NULL || parent->user_data != NULL, FALSE);
  _thunar_return_val_if_fail (parent == NULL || parent->stamp == model->stamp, FALSE);

  if (G_LIKELY (parent != NULL))
    children = g_node_first_child (parent->user_data);
  else
    children = g_node_first_child (model->root);

  if (G_LIKELY (children != NULL))
    {
      GTK_TREE_ITER_INIT (*iter, model->stamp, children);
      return TRUE;
    }

  return FALSE;
}



static gboolean
thunar_tree_model_iter_has_child (GtkTreeModel *tree_model,
                                  GtkTreeIter  *iter)
{
  _thunar_return_val_if_fail (iter->stamp == THUNAR_TREE_MODEL (tree_model)->stamp, FALSE);
  _thunar_return_val_if_fail (iter->user_data != NULL, FALSE);

  return (g_node_first_child (iter->user_data) != NULL);
}



static gint
thunar_tree_model_iter_n_children (GtkTreeModel *tree_model,
                                   GtkTreeIter  *iter)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (tree_model);

  _thunar_return_val_if_fail (iter == NULL || iter->user_data != NULL, 0);
  _thunar_return_val_if_fail (iter == NULL || iter->stamp == model->stamp, 0);

  return g_node_n_children ((iter == NULL) ? model->root : iter->user_data);
}



static gboolean
thunar_tree_model_iter_nth_child (GtkTreeModel *tree_model,
                                  GtkTreeIter  *iter,
                                  GtkTreeIter  *parent,
                                  gint          n)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (tree_model);
  GNode           *child;

  _thunar_return_val_if_fail (parent == NULL || parent->user_data != NULL, FALSE);
  _thunar_return_val_if_fail (parent == NULL || parent->stamp == model->stamp, FALSE);

  child = g_node_nth_child ((parent != NULL) ? parent->user_data : model->root, n);
  if (G_LIKELY (child != NULL))
    {
      GTK_TREE_ITER_INIT (*iter, model->stamp, child);
      return TRUE;
    }

  return FALSE;
}



static gboolean
thunar_tree_model_iter_parent (GtkTreeModel *tree_model,
                               GtkTreeIter  *iter,
                               GtkTreeIter  *child)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (tree_model);
  GNode           *parent;

  _thunar_return_val_if_fail (iter != NULL, FALSE);
  _thunar_return_val_if_fail (child->user_data != NULL, FALSE);
  _thunar_return_val_if_fail (child->stamp == model->stamp, FALSE);

  /* check if we have a parent for iter */
  parent = G_NODE (child->user_data)->parent;
  if (G_LIKELY (parent != model->root))
    {
      GTK_TREE_ITER_INIT (*iter, model->stamp, parent);
      return TRUE;
    }
  else
    {
      /* no "real parent" for this node */
      return FALSE;
    }
}



static void
thunar_tree_model_ref_node (GtkTreeModel *tree_model,
                            GtkTreeIter  *iter)
{
  ThunarTreeModelItem *item;
  ThunarTreeModel     *model = THUNAR_TREE_MODEL (tree_model);
  GNode               *node;

  _thunar_return_if_fail (iter->user_data != NULL);
  _thunar_return_if_fail (iter->stamp == model->stamp);

  /* determine the node for the iterator */
  node = G_NODE (iter->user_data);
  if (G_UNLIKELY (node == model->root))
    return;

  /* increment the reference count */
  item = node->data;
  if (item != NULL)
    item->ref_count += 1;
}



static void
thunar_tree_model_unref_node (GtkTreeModel *tree_model,
                              GtkTreeIter  *iter)
{
  ThunarTreeModelItem *item;
  ThunarTreeModel     *model = THUNAR_TREE_MODEL (tree_model);
  GNode               *node;

  _thunar_return_if_fail (iter->user_data != NULL);
  _thunar_return_if_fail (iter->stamp == model->stamp);

  /* determine the node for the iterator */
  node = G_NODE (iter->user_data);
  if (G_UNLIKELY (node == model->root))
    return;

  /* decrement the reference count */
  item = node->data;
  if (G_LIKELY (item != NULL))
    item->ref_count -= 1;

  /* NOTE: we don't cleanup nodes when the item ref count is zero,
   * because GtkTreeView also does a lot of reffing when scrolling the
   * tree, which results in all sorts for glitches */
}



static gint
thunar_tree_model_cmp_array (gconstpointer a,
                             gconstpointer b,
                             gpointer      user_data)
{
  _thunar_return_val_if_fail (THUNAR_IS_TREE_MODEL (user_data), 0);

  /* just sort by name (case-sensitive) */
  return thunar_file_compare_by_name (THUNAR_TREE_MODEL_ITEM (((const SortTuple *) a)->node->data)->file,
                                      THUNAR_TREE_MODEL_ITEM (((const SortTuple *) b)->node->data)->file,
                                      THUNAR_TREE_MODEL (user_data)->sort_case_sensitive);
}



static void
thunar_tree_model_sort (ThunarTreeModel *model,
                        GNode           *node)
{
  GtkTreePath *path;
  GtkTreeIter  iter;
  SortTuple   *sort_array;
  GNode       *child_node;
  guint        n_children;
  gint        *new_order;
  guint        n;

  _thunar_return_if_fail (THUNAR_IS_TREE_MODEL (model));

  /* determine the number of children of the node */
  n_children = g_node_n_children (node);
  if (G_UNLIKELY (n_children <= 1))
    return;

  /* be sure to not overuse the stack */
  if (G_LIKELY (n_children < 500))
    sort_array = g_newa (SortTuple, n_children);
  else
    sort_array = g_new (SortTuple, n_children);

  /* generate the sort array of tuples */
  for (child_node = g_node_first_child (node), n = 0; n < n_children; child_node = g_node_next_sibling (child_node), ++n)
    {
      _thunar_return_if_fail (child_node != NULL);
      _thunar_return_if_fail (child_node->data != NULL);

      sort_array[n].node = child_node;
      sort_array[n].offset = n;
    }

  /* sort the array using QuickSort */
  g_qsort_with_data (sort_array, n_children, sizeof (SortTuple), thunar_tree_model_cmp_array, model);

  /* start out with an empty child list */
  node->children = NULL;

  /* update our internals and generate the new order */
  new_order = g_newa (gint, n_children);
  for (n = 0; n < n_children; ++n)
    {
      /* yeppa, there's the new offset */
      new_order[n] = sort_array[n].offset;

      /* unlink and reinsert */
      sort_array[n].node->next = NULL;
      sort_array[n].node->prev = NULL;
      sort_array[n].node->parent = NULL;
      g_node_append (node, sort_array[n].node);
    }

  /* determine the iterator for the parent node */
  GTK_TREE_ITER_INIT (iter, model->stamp, node);

  /* tell the view about the new item order */
  path = gtk_tree_model_get_path (GTK_TREE_MODEL (model), &iter);
  gtk_tree_model_rows_reordered (GTK_TREE_MODEL (model), path, &iter, new_order);
  gtk_tree_path_free (path);

  /* cleanup if we used the heap */
  if (G_UNLIKELY (n_children >= 500))
    g_free (sort_array);
}



static gboolean
thunar_tree_model_cleanup_idle (gpointer user_data)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (user_data);

  /* walk through the tree and release all the nodes with a ref count of 0 */
  g_node_traverse (model->root, G_PRE_ORDER, G_TRAVERSE_ALL, -1,
                   thunar_tree_model_node_traverse_cleanup, model);

  return FALSE;
}



static void
thunar_tree_model_cleanup_idle_destroy (gpointer user_data)
{
  THUNAR_TREE_MODEL (user_data)->cleanup_idle_id = 0;
}



static void
thunar_tree_model_item_files_changed (ThunarTreeModelItem *item,
                                      GHashTable          *files,
                                      ThunarFolder        *folder)
{
  gpointer       key;
  GHashTableIter iter;

  _thunar_return_if_fail (THUNAR_IS_FOLDER (folder));
  _thunar_return_if_fail (item->folder == folder);

  /* traverse the model and emit "row-changed" for the file's nodes */
  g_hash_table_iter_init (&iter, files);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    {
      ThunarFile *file = THUNAR_FILE (key);
      ThunarFile *parent;
      GNode      *parent_node;
      GNode      *node;

      /* we only care for directories here */
      if (!thunar_file_is_directory (file))
        continue;

      parent = thunar_file_get_parent (file, NULL);
      if (parent == NULL)
        continue;

      parent_node = g_hash_table_lookup (item->model->subdirs, parent);
      g_object_unref (parent);

      if (parent_node == NULL)
        continue;

      /* if it is in hidden list but not hidden anymore then add the new file */
      if (g_hash_table_contains (item->hidden_files, file) && thunar_tree_model_is_file_visible (item->model, file))
        {
          thunar_tree_model_add_child (item->model, parent_node, file);
          g_hash_table_remove (item->hidden_files, file);
          continue;
        }

      node = g_hash_table_lookup (item->model->subdirs, file);

      /* if it is not hidden but has turned hidden hide it */
      if (node != NULL && !thunar_tree_model_is_file_visible (item->model, file))
        {
          g_hash_table_add (item->hidden_files, g_object_ref (file));
          thunar_tree_model_remove_child (item->model, parent_node, node);
          continue;
        }

      g_node_traverse (item->model->root, G_PRE_ORDER, G_TRAVERSE_ALL, -1, thunar_tree_model_node_traverse_changed, file);
    }
}



static void
thunar_tree_model_device_changed (ThunarDeviceMonitor *device_monitor,
                                  ThunarDevice        *device,
                                  ThunarTreeModel     *model)
{
  ThunarTreeModelItem *item = NULL;
  GtkTreePath         *path;
  GtkTreeIter          iter;
  GFile               *mount_point;
  GNode               *node;

  _thunar_return_if_fail (THUNAR_IS_DEVICE_MONITOR (device_monitor));
  _thunar_return_if_fail (model->device_monitor == device_monitor);
  _thunar_return_if_fail (THUNAR_IS_DEVICE (device));
  _thunar_return_if_fail (THUNAR_IS_TREE_MODEL (model));

  /* lookup the volume in the item list */
  for (node = model->root->children; node != NULL; node = node->next)
    {
      item = THUNAR_TREE_MODEL_ITEM (node->data);
      if (item->device == device)
        break;
    }

  /* verify that we actually found the item */
  _thunar_assert (item != NULL);
  _thunar_assert (item->device == device);

  /* check if the volume is mounted and we don't have a file yet */
  if (thunar_device_is_mounted (device) && item->file == NULL)
    {
      mount_point = thunar_device_get_root (device);
      if (mount_point != NULL)
        {
          /* try to determine the file for the mount point */
          item->file = thunar_file_get (mount_point, NULL);

          /* because the volume node is already reffed, we need to load the folder manually here */
          thunar_tree_model_load_node (model, node);

          g_object_unref (mount_point);
        }
    }
  else if (!thunar_device_is_mounted (device) && item->file != NULL)
    {
      /* reset the item for the node */
      thunar_tree_model_item_reset (item);

      /* release all child nodes */
      while (node->children != NULL)
        g_node_traverse (node->children, G_POST_ORDER, G_TRAVERSE_ALL, -1, thunar_tree_model_node_traverse_remove, model);

      /* append the dummy node */
      thunar_tree_model_node_insert_dummy (node, model);
    }

  /* generate an iterator for the item */
  GTK_TREE_ITER_INIT (iter, model->stamp, node);

  /* tell the view that the volume has changed in some way */
  path = gtk_tree_model_get_path (GTK_TREE_MODEL (model), &iter);
  gtk_tree_model_row_changed (GTK_TREE_MODEL (model), path, &iter);
  gtk_tree_path_free (path);
}



static void
thunar_tree_model_device_pre_unmount (ThunarDeviceMonitor *device_monitor,
                                      ThunarDevice        *device,
                                      GFile               *root_file,
                                      ThunarTreeModel     *model)
{
  GNode *node;

  _thunar_return_if_fail (THUNAR_IS_DEVICE_MONITOR (device_monitor));
  _thunar_return_if_fail (model->device_monitor == device_monitor);
  _thunar_return_if_fail (THUNAR_IS_DEVICE (device));
  _thunar_return_if_fail (G_IS_FILE (root_file));
  _thunar_return_if_fail (THUNAR_IS_TREE_MODEL (model));

  /* lookup the node for the volume */
  for (node = model->root->children; node != NULL; node = node->next)
    if (THUNAR_TREE_MODEL_ITEM (node->data)->device == device)
      break;

  /* check if we have a node */
  if (G_UNLIKELY (node == NULL))
    return;

  /* reset the item for the node */
  thunar_tree_model_item_reset (node->data);

  /* remove all child nodes */
  while (node->children != NULL)
    g_node_traverse (node->children, G_POST_ORDER, G_TRAVERSE_ALL, -1, thunar_tree_model_node_traverse_remove, model);

  /* add the dummy node */
  thunar_tree_model_node_insert_dummy (node, model);
}



static void
thunar_tree_model_device_added (ThunarDeviceMonitor *device_monitor,
                                ThunarDevice        *device,
                                ThunarTreeModel     *model)
{
  ThunarTreeModelItem *item;
  GtkTreePath         *path;
  GtkTreeIter          iter;
  GNode               *node;

  _thunar_return_if_fail (THUNAR_IS_DEVICE_MONITOR (device_monitor));
  _thunar_return_if_fail (model->device_monitor == device_monitor);
  _thunar_return_if_fail (THUNAR_IS_DEVICE (device));
  _thunar_return_if_fail (THUNAR_IS_TREE_MODEL (model));

  /* check if the new node should be inserted after "File System" or "Network" */
  if (model->network && thunar_device_get_kind (device) == THUNAR_DEVICE_KIND_MOUNT_REMOTE)
    node = model->network;
  else
    node = model->file_system;

  /* fallback to the last child of the root node */
  if (node == NULL)
    node = g_node_last_child (model->root);

  /* determine the position for the new node in the item list */
  for (; node->next != NULL; node = node->next)
    {
      item = THUNAR_TREE_MODEL_ITEM (node->next->data);
      if (item->device == NULL)
        break;

      if (thunar_device_compare_by_name (item->device, device) > 0)
        break;
    }

  /* allocate a new item for the volume */
  item = thunar_tree_model_item_new_with_device (model, device);

  /* insert the new node */
  node = g_node_insert_data_after (model->root, node, item);

  /* determine the iterator for the new node */
  GTK_TREE_ITER_INIT (iter, model->stamp, node);

  /* tell the view about the new node */
  path = gtk_tree_model_get_path (GTK_TREE_MODEL (model), &iter);
  gtk_tree_model_row_inserted (GTK_TREE_MODEL (model), path, &iter);
  gtk_tree_path_free (path);

  /* add the dummy node */
  thunar_tree_model_node_insert_dummy (node, model);
}



static void
thunar_tree_model_device_removed (ThunarDeviceMonitor *device_monitor,
                                  ThunarDevice        *device,
                                  ThunarTreeModel     *model)
{
  GNode *node;

  _thunar_return_if_fail (THUNAR_IS_DEVICE_MONITOR (device_monitor));
  _thunar_return_if_fail (model->device_monitor == device_monitor);
  _thunar_return_if_fail (THUNAR_IS_DEVICE (device));
  _thunar_return_if_fail (THUNAR_IS_TREE_MODEL (model));

  /* find the device */
  for (node = model->root->children; node != NULL; node = node->next)
    if (THUNAR_TREE_MODEL_ITEM (node->data)->device == device)
      break;

  /* something is broken if we don't have an item here */
  _thunar_assert (node != NULL);
  _thunar_assert (THUNAR_TREE_MODEL_ITEM (node->data)->device == device);

  /* drop the node from the model */
  g_node_traverse (node, G_POST_ORDER, G_TRAVERSE_ALL, -1, thunar_tree_model_node_traverse_remove, model);
}



static ThunarTreeModelItem *
thunar_tree_model_item_new_with_file (ThunarTreeModel *model,
                                      ThunarFile      *file)
{
  ThunarTreeModelItem *item;

  item = g_slice_new0 (ThunarTreeModelItem);
  item->file = THUNAR_FILE (g_object_ref (G_OBJECT (file)));
  item->folder = NULL;
  item->device = NULL;
  item->model = model;
  item->load_idle_id = 0;
  item->ref_count = 0;
  item->can_expand = can_expand_unknown;

  item->hidden_files = g_hash_table_new_full (g_direct_hash, g_direct_equal, g_object_unref, NULL);

  return item;
}



static ThunarTreeModelItem *
thunar_tree_model_item_new_with_device (ThunarTreeModel *model,
                                        ThunarDevice    *device)
{
  ThunarTreeModelItem *item;
  GFile               *mount_point;

  item = g_slice_new0 (ThunarTreeModelItem);
  item->device = THUNAR_DEVICE (g_object_ref (G_OBJECT (device)));
  item->model = model;
  item->folder = NULL;
  item->file = NULL;
  item->load_idle_id = 0;
  item->ref_count = 0;
  item->can_expand = can_expand_unknown;

  item->hidden_files = g_hash_table_new_full (g_direct_hash, g_direct_equal, g_object_unref, NULL);

  /* check if the volume is mounted */
  if (thunar_device_is_mounted (device))
    {
      mount_point = thunar_device_get_root (device);
      if (G_LIKELY (mount_point != NULL))
        {
          /* try to determine the file for the mount point */
          item->file = thunar_file_get (mount_point, NULL);
          g_object_unref (mount_point);
        }
    }

  return item;
}



static void
thunar_tree_model_item_free (ThunarTreeModelItem *item)
{
  /* disconnect from the volume */
  if (G_UNLIKELY (item->device != NULL))
    g_object_unref (item->device);

  /* reset the remaining resources */
  thunar_tree_model_item_reset (item);

  g_hash_table_destroy (item->hidden_files);

  /* release the item */
  g_slice_free (ThunarTreeModelItem, item);
}



static void
thunar_tree_model_item_reset (ThunarTreeModelItem *item)
{
  /* cancel any pending load idle source */
  if (G_UNLIKELY (item->load_idle_id != 0))
    g_source_remove (item->load_idle_id);

  g_hash_table_remove_all (item->hidden_files);

  /* disconnect from the folder */
  if (G_LIKELY (item->folder != NULL))
    {
      g_signal_handlers_disconnect_by_data (G_OBJECT (item->folder), item);
      g_object_unref (G_OBJECT (item->folder));
      item->folder = NULL;
    }

  /* disconnect from the file */
  if (G_LIKELY (item->file != NULL))
    {
      /* release and reset the file */
      g_hash_table_remove (item->model->subdirs, item->file);
      g_object_unref (G_OBJECT (item->file));
      item->file = NULL;
    }
}



void
thunar_tree_model_load_node (ThunarTreeModel *model,
                             GNode           *node)
{
  ThunarTreeModelItem *item = THUNAR_TREE_MODEL_ITEM (node->data);

  _thunar_return_if_fail (THUNAR_IS_FILE (item->file) || THUNAR_IS_DEVICE (item->device));

  /* schedule the "load" idle source (if not already done) */
  if (G_LIKELY (item->load_idle_id == 0 && item->folder == NULL))
    {
      item->load_idle_id = g_idle_add_full (G_PRIORITY_HIGH, thunar_tree_model_item_load_idle,
                                            item, thunar_tree_model_item_load_idle_destroy);
    }
}



static void
thunar_tree_model_item_files_added (ThunarTreeModelItem *item,
                                    GHashTable          *files,
                                    ThunarFolder        *folder)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (item->model);
  ThunarFile      *file;
  GNode           *node = NULL;
  GHashTableIter   iter;
  gpointer         key;

  _thunar_return_if_fail (THUNAR_IS_FOLDER (folder));
  _thunar_return_if_fail (item->folder == folder);

  /* someone added files to trash ... let's just update the trash icon and return */
  if (thunar_file_is_trash (thunar_folder_get_corresponding_file (folder)))
    {
      node = g_node_find (model->root, G_POST_ORDER, G_TRAVERSE_ALL, item);
      thunar_tree_model_node_traverse_changed (node, thunar_folder_get_corresponding_file (folder));
      return;
    }

  /* process all specified files */
  g_hash_table_iter_init (&iter, files);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    {
      /* we don't care for anything except folders */
      file = THUNAR_FILE (key);
      if (!thunar_file_is_directory (file))
        continue;

      /* lookup the node for the item (on-demand) */
      if (G_UNLIKELY (node == NULL))
        node = g_node_find (model->root, G_POST_ORDER, G_TRAVERSE_ALL, item);
      _thunar_return_if_fail (node != NULL);

      if (!thunar_tree_model_is_file_visible (model, file) && !g_hash_table_contains (item->hidden_files, file))
        {
          g_hash_table_add (item->hidden_files, g_object_ref (file));
          continue;
        }

      if (!g_hash_table_contains (model->subdirs, file))
        thunar_tree_model_add_child (model, node, file);
    }

  /* sort the folders if any new ones were added */
  if (G_LIKELY (node != NULL))
    thunar_tree_model_sort (model, node);
}



static void
thunar_tree_model_item_files_removed (ThunarTreeModelItem *item,
                                      GHashTable          *files,
                                      ThunarFolder        *folder)
{
  ThunarTreeModel *model = item->model;
  GtkTreePath     *path;
  GtkTreeIter      iter;
  GNode           *child_node = NULL;
  GNode           *node;
  GHashTableIter   file_iter;
  gpointer         key;

  _thunar_return_if_fail (THUNAR_IS_FOLDER (folder));
  _thunar_return_if_fail (item->folder == folder);

  /* determine the node for the folder */
  node = g_node_find (model->root, G_POST_ORDER, G_TRAVERSE_ALL, item);
  _thunar_return_if_fail (node != NULL);

  /* someone removed files from trash ..let's just update the trash icon */
  if (thunar_file_is_trash (thunar_folder_get_corresponding_file (folder)))
    {
      thunar_tree_model_node_traverse_changed (node, thunar_folder_get_corresponding_file (folder));
      return;
    }

  /* process all files */
  g_hash_table_iter_init (&file_iter, files);
  while (g_hash_table_iter_next (&file_iter, &key, NULL))
    {
      ThunarFile *file = THUNAR_FILE (key);

      if (g_hash_table_contains (item->hidden_files, file))
        {
          g_hash_table_remove (item->hidden_files, file);
          continue;
        }

      /* find the child node for the file */
      child_node = g_hash_table_lookup (model->subdirs, file);

      if (child_node == NULL)
        continue;

      /* drop the child node (and all descendant nodes) from the model */
      g_node_traverse (child_node, G_POST_ORDER, G_TRAVERSE_ALL, -1, thunar_tree_model_node_traverse_remove, model);
    }

  /* check if all children of the node where dropped */
  if (child_node != NULL && G_UNLIKELY (node->children == NULL))
    {
      /* determine the iterator for the folder node */
      GTK_TREE_ITER_INIT (iter, model->stamp, node);

      /* emit "row-has-child-toggled" for the folder node */
      path = gtk_tree_model_get_path (GTK_TREE_MODEL (model), &iter);
      gtk_tree_model_row_has_child_toggled (GTK_TREE_MODEL (model), path, &iter);
      gtk_tree_path_free (path);
    }
}



static void
thunar_tree_model_item_drop_dummy (ThunarTreeModelItem *item,
                                   GParamSpec          *pspec,
                                   ThunarFolder        *folder)
{
  GNode *node;

  _thunar_return_if_fail (THUNAR_IS_FOLDER (folder));
  _thunar_return_if_fail (item->folder == folder);
  _thunar_return_if_fail (THUNAR_IS_TREE_MODEL (item->model));

  /* be sure to drop the dummy child node once the folder is loaded */
  if (G_LIKELY (!thunar_folder_get_loading (folder)))
    {
      /* lookup the node for the item... */
      node = g_node_find (item->model->root, G_POST_ORDER, G_TRAVERSE_ALL, item);
      _thunar_return_if_fail (node != NULL);

      /* ...and drop the dummy for the node */
      if (G_NODE_HAS_DUMMY (node))
        thunar_tree_model_node_drop_dummy (node, item->model);
    }
}



static void
thunar_tree_model_node_update_show_hidden_recursive (ThunarTreeModel *model,
                                                     GNode           *node)
{
  GHashTableIter       iter;
  gpointer             key;
  ThunarTreeModelItem *item;

  /* we have a dummy node here! */
  if (G_NODE_HAS_DUMMY (node))
    return;

  /* iterate on all children */
  for (GNode *child = node->children; child != NULL; child = child->next)
    thunar_tree_model_node_update_show_hidden_recursive (model, child);

  if (node == model->root)
    return;

  item = THUNAR_TREE_MODEL_ITEM (node->data);

  g_hash_table_iter_init (&iter, item->hidden_files);

  /* check if we have to show some files from the hidden table */
  while (g_hash_table_iter_next (&iter, &key, NULL))
    {
      if (thunar_tree_model_is_file_visible (model, THUNAR_FILE (key)))
        {
          thunar_tree_model_add_child (model, node, THUNAR_FILE (key));
          g_hash_table_iter_remove (&iter);
        }
    }

  /* check if we need to hide some files */
  for (GNode *child = node->children; child != NULL;)
    {
      ThunarTreeModelItem *child_item = THUNAR_TREE_MODEL_ITEM (child->data);

      GNode *temp_node = child;
      child = child->next;

      /* possibly we need to hide some files now */
      if (child_item->file != NULL && !thunar_tree_model_is_file_visible (model, child_item->file))
        {
          /* Add to hidden files */
          g_hash_table_add (item->hidden_files, g_object_ref (child_item->file));

          /* Remove this node */
          thunar_tree_model_remove_child (model, node, temp_node);
        }
    }
}



static void
thunar_tree_model_set_show_hidden (ThunarTreeModel *model,
                                   gboolean         show_hidden)
{
  if (model->show_hidden == show_hidden)
    return;

  model->show_hidden = show_hidden;

  if (model->root != NULL)
    {
      thunar_tree_model_node_update_show_hidden_recursive (model, model->root);

      /* resort the model with the new setting */
      g_node_traverse (model->root, G_POST_ORDER, G_TRAVERSE_NON_LEAVES, -1, thunar_tree_model_node_traverse_sort, model);
    }
}



static gboolean
thunar_tree_model_item_load_idle (gpointer user_data)
{
  ThunarTreeModelItem *item = user_data;
  GFile               *mount_point;
  GHashTable          *files;

  _thunar_return_val_if_fail (item->folder == NULL, FALSE);

  /* check if we don't have a file yet and this is a mounted volume */
  if (item->file == NULL && item->device != NULL && thunar_device_is_mounted (item->device))
    {
      mount_point = thunar_device_get_root (item->device);
      if (G_LIKELY (mount_point != NULL))
        {
          /* try to determine the file for the mount point */
          item->file = thunar_file_get (mount_point, NULL);
          g_object_unref (mount_point);
        }
    }

  /* verify that we have a file */
  if (G_LIKELY (item->file != NULL) && item->folder == NULL)
    {
      /* do not load `Recent` to avoid slowing down the view */
      if (thunar_file_is_recent (item->file))
        return FALSE;

      /* open the folder for the item */
      item->folder = thunar_folder_get_for_file (item->file);
      if (G_LIKELY (item->folder != NULL))
        {
          /* connect signals */
          g_signal_connect_swapped (G_OBJECT (item->folder), "files-added", G_CALLBACK (thunar_tree_model_item_files_added), item);
          g_signal_connect_swapped (G_OBJECT (item->folder), "files-removed", G_CALLBACK (thunar_tree_model_item_files_removed), item);
          g_signal_connect_swapped (G_OBJECT (item->folder), "files-changed", G_CALLBACK (thunar_tree_model_item_files_changed), item);
          g_signal_connect_swapped (G_OBJECT (item->folder), "notify::loading", G_CALLBACK (thunar_tree_model_item_drop_dummy), item);

          /* If the folder is already loaded, directly update the loading state */
          if (!thunar_folder_get_loading (item->folder))
            thunar_tree_model_item_drop_dummy (item, NULL, item->folder);

          /* load the initial set of files (if any) */
          files = thunar_folder_get_files (item->folder);
          if (G_UNLIKELY (files != NULL))
            thunar_tree_model_item_files_added (item, files, item->folder);
        }
    }

  return FALSE;
}



static void
thunar_tree_model_item_load_idle_destroy (gpointer user_data)
{
  THUNAR_TREE_MODEL_ITEM (user_data)->load_idle_id = 0;
}



static void
thunar_tree_model_node_insert_dummy (GNode           *parent,
                                     ThunarTreeModel *model)
{
  GNode       *node;
  GtkTreeIter  iter;
  GtkTreePath *path;

  _thunar_return_if_fail (THUNAR_IS_TREE_MODEL (model));
  _thunar_return_if_fail (g_node_n_children (parent) == 0);

  /* No dummy node if it is clear that this node cannot be expanded */
  if (THUNAR_TREE_MODEL_ITEM (parent->data)->can_expand == can_expand_no)
    return;

  /* add the dummy node */
  node = g_node_append_data (parent, NULL);

  /* determine the iterator for the dummy node */
  GTK_TREE_ITER_INIT (iter, model->stamp, node);

  /* tell the view about the dummy node */
  path = gtk_tree_model_get_path (GTK_TREE_MODEL (model), &iter);
  gtk_tree_model_row_inserted (GTK_TREE_MODEL (model), path, &iter);
  gtk_tree_path_free (path);
}



static void
thunar_tree_model_node_drop_dummy (GNode           *node,
                                   ThunarTreeModel *model)
{
  GtkTreePath *path;
  GtkTreeIter  iter;

  _thunar_return_if_fail (THUNAR_IS_TREE_MODEL (model));
  _thunar_return_if_fail (G_NODE_HAS_DUMMY (node) && g_node_n_children (node) == 1);

  /* determine the iterator for the dummy */
  GTK_TREE_ITER_INIT (iter, model->stamp, node->children);

  /* determine the path for the iterator */
  path = gtk_tree_model_get_path (GTK_TREE_MODEL (model), &iter);
  if (G_LIKELY (path != NULL))
    {
      /* notify the view */
      gtk_tree_model_row_deleted (GTK_TREE_MODEL (model), path);

      /* drop the dummy from the model */
      g_node_destroy (node->children);

      /* determine the iter to the parent node */
      GTK_TREE_ITER_INIT (iter, model->stamp, node);

      /* determine the path to the parent node */
      gtk_tree_path_up (path);

      /* emit a "row-has-child-toggled" for the parent */
      gtk_tree_model_row_has_child_toggled (GTK_TREE_MODEL (model), path, &iter);

      /* release the path */
      gtk_tree_path_free (path);
    }
}



static gboolean
thunar_tree_model_node_traverse_cleanup (GNode   *node,
                                         gpointer user_data)
{
  ThunarTreeModelItem *item = node->data;
  ThunarTreeModel     *model = THUNAR_TREE_MODEL (user_data);

  if (item && item->folder != NULL && item->ref_count == 0)
    {
      /* disconnect from the folder */
      g_signal_handlers_disconnect_by_data (G_OBJECT (item->folder), item);
      g_hash_table_remove (model->subdirs, item->file);
      g_object_unref (G_OBJECT (item->folder));
      item->folder = NULL;

      /* remove all the children of the node */
      while (node->children)
        g_node_traverse (node->children, G_POST_ORDER, G_TRAVERSE_ALL, -1,
                         thunar_tree_model_node_traverse_remove, model);
    }

  return FALSE;
}



static gboolean
thunar_tree_model_node_traverse_changed (GNode   *node,
                                         gpointer user_data)
{
  ThunarTreeModel     *model;
  GtkTreePath         *path;
  GtkTreeIter          iter;
  ThunarFile          *file = THUNAR_FILE (user_data);
  ThunarTreeModelItem *item = THUNAR_TREE_MODEL_ITEM (node->data);

  /* check if the node's file is the file that changed */
  if (G_UNLIKELY (item != NULL && item->file == file))
    {
      /* determine the tree model from the item */
      model = THUNAR_TREE_MODEL_ITEM (node->data)->model;

      /* determine the iterator for the node */
      GTK_TREE_ITER_INIT (iter, model->stamp, node);

      /* check if the changed node is not one of the root nodes */
      if (G_LIKELY (node->parent != model->root))
        {
          /* need to re-sort as the name of the file may have changed */
          thunar_tree_model_sort (model, node->parent);
        }

      /* determine the path for the node */
      path = gtk_tree_model_get_path (GTK_TREE_MODEL (model), &iter);
      if (G_LIKELY (path != NULL))
        {
          /* emit "row-changed" */
          gtk_tree_model_row_changed (GTK_TREE_MODEL (model), path, &iter);
          gtk_tree_path_free (path);
        }

      /* stop traversing */
      return TRUE;
    }

  /* continue traversing */
  return FALSE;
}



static gboolean
thunar_tree_model_remove_child (ThunarTreeModel *model, GNode *parent, GNode *node)
{
  GtkTreeIter  iter;
  GtkTreePath *path;

  if (G_NODE_HAS_DUMMY (node))
    {
      thunar_tree_model_node_drop_dummy (node, model);
    }
  else
    {
      /*
       * Remove children first. Each recursive call emits row-deleted
       * for that child subtree.
       */
      while (node->children != NULL)
        thunar_tree_model_remove_child (model, node, node->children);
    }

  /* determine the iterator for the node*/
  GTK_TREE_ITER_INIT (iter, model->stamp, node);

  /* determine the path for the node */
  path = gtk_tree_model_get_path (GTK_TREE_MODEL (model), &iter);
  if (G_UNLIKELY (path == NULL))
    return TRUE;

  /* emit a "row-deleted" */
  gtk_tree_model_row_deleted (GTK_TREE_MODEL (model), path);

  /* release the item for the node */
  thunar_tree_model_node_traverse_free (node, NULL);

  /* remove the node from the tree */
  g_node_destroy (node);

  /* release the path */
  gtk_tree_path_free (path);

  /* if that was the last node of parent, we need to signal */
  if (G_UNLIKELY (parent->children == NULL))
    {
      GtkTreePath *parent_path;

      /* determine the iterator for the folder node */
      GTK_TREE_ITER_INIT (iter, model->stamp, parent);

      /* emit "row-has-child-toggled" for the folder node */
      parent_path = gtk_tree_model_get_path (GTK_TREE_MODEL (model), &iter);
      gtk_tree_model_row_has_child_toggled (GTK_TREE_MODEL (model), parent_path, &iter);
      gtk_tree_path_free (parent_path);
    }

  return FALSE;
}



static gboolean
thunar_tree_model_node_traverse_remove (GNode   *node,
                                        gpointer user_data)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (user_data);
  GtkTreeIter      iter;
  GtkTreePath     *path;

  _thunar_return_val_if_fail (node->children == NULL, FALSE);

  /* determine the iterator for the node */
  GTK_TREE_ITER_INIT (iter, model->stamp, node);

  /* determine the path for the node */
  path = gtk_tree_model_get_path (GTK_TREE_MODEL (model), &iter);
  if (G_LIKELY (path != NULL))
    {
      /* emit a "row-deleted" */
      gtk_tree_model_row_deleted (GTK_TREE_MODEL (model), path);

      /* release the item for the node */
      thunar_tree_model_node_traverse_free (node, user_data);

      /* remove the node from the tree */
      g_node_destroy (node);

      /* release the path */
      gtk_tree_path_free (path);
    }

  return FALSE;
}



static gboolean
thunar_tree_model_node_traverse_sort (GNode   *node,
                                      gpointer user_data)
{
  ThunarTreeModel *model = THUNAR_TREE_MODEL (user_data);

  /* we don't want to sort the children of the root node */
  if (G_LIKELY (node != model->root))
    thunar_tree_model_sort (model, node);

  return FALSE;
}



static gboolean
thunar_tree_model_node_traverse_free (GNode   *node,
                                      gpointer user_data)
{
  if (G_LIKELY (node->data != NULL))
    thunar_tree_model_item_free (node->data);
  return FALSE;
}



/**
 * thunar_tree_model_get_case_sensitive:
 * @model : a #ThunarTreeModel.
 *
 * Returns %TRUE if the sorting for @model is done
 * in a case-sensitive manner.
 *
 * Return value: %TRUE if @model is sorted case-sensitive.
 **/
static gboolean
thunar_tree_model_get_case_sensitive (ThunarTreeModel *model)
{
  _thunar_return_val_if_fail (THUNAR_IS_TREE_MODEL (model), FALSE);
  return model->sort_case_sensitive;
}



/**
 * thunar_tree_model_set_case_sensitive:
 * @model          : a #ThunarTreeModel.
 * @case_sensitive : %TRUE to sort @model case-sensitive.
 *
 * If @case_sensitive is %TRUE the @model will be sorted
 * in a case-sensitive manner.
 **/
static void
thunar_tree_model_set_case_sensitive (ThunarTreeModel *model,
                                      gboolean         case_sensitive)
{
  _thunar_return_if_fail (THUNAR_IS_TREE_MODEL (model));

  /* normalize the setting */
  case_sensitive = !!case_sensitive;

  /* check if we have a new setting */
  if (model->sort_case_sensitive != case_sensitive)
    {
      /* apply the new setting */
      model->sort_case_sensitive = case_sensitive;

      /* resort the model with the new setting */
      g_node_traverse (model->root, G_POST_ORDER, G_TRAVERSE_NON_LEAVES, -1, thunar_tree_model_node_traverse_sort, model);

      /* notify listeners */
      g_object_notify (G_OBJECT (model), "case-sensitive");
    }
}



/**
 * thunar_tree_model_cleanup:
 * @model : a #ThunarTreeModel.
 *
 * Walks all the folders in the #ThunarTreeModel and release them when
 * they are unused by the treeview.
 **/
void
thunar_tree_model_cleanup (ThunarTreeModel *model)
{
  _thunar_return_if_fail (THUNAR_IS_TREE_MODEL (model));

  /* schedule an idle cleanup, if not already done */
  if (model->cleanup_idle_id == 0)
    {
      model->cleanup_idle_id = g_timeout_add_full (G_PRIORITY_LOW, 500, thunar_tree_model_cleanup_idle,
                                                   model, thunar_tree_model_cleanup_idle_destroy);
    }
}



/**
 * thunar_tree_model_add_child:
 * @model : a #ThunarTreeModel.
 * @node : GNode to add a child
 * @file : #ThunarFile to be added
 *
 * Creates a new #ThunarTreeModelItem as a child of @node and stores a reference to the passed @file
 * Automatically creates/removes dummy items if required
 **/
void
thunar_tree_model_add_child (ThunarTreeModel *model,
                             GNode           *node,
                             ThunarFile      *file)
{
  ThunarTreeModelItem *child_item;
  GNode               *child_node;
  GtkTreeIter          child_iter;
  GtkTreePath         *child_path;

  _thunar_return_if_fail (THUNAR_IS_TREE_MODEL (model));
  _thunar_return_if_fail (THUNAR_IS_FILE (file));

  /* allocate a new item for the file */
  child_item = thunar_tree_model_item_new_with_file (model, file);

  /* check if the node has only the dummy child */
  if (G_UNLIKELY (G_NODE_HAS_DUMMY (node)))
    {
      /* replace the dummy node with the new node */
      child_node = g_node_first_child (node);
      child_node->data = child_item;

      /* determine the tree iter for the child */
      GTK_TREE_ITER_INIT (child_iter, model->stamp, child_node);

      /* emit a "row-changed" for the new node */
      child_path = gtk_tree_model_get_path (GTK_TREE_MODEL (model), &child_iter);
      gtk_tree_model_row_changed (GTK_TREE_MODEL (model), child_path, &child_iter);
      gtk_tree_path_free (child_path);
    }
  else
    {
      /* insert a new item for the child */
      child_node = g_node_append_data (node, child_item);

      /* determine the tree iter for the child */
      GTK_TREE_ITER_INIT (child_iter, model->stamp, child_node);

      /* emit a "row-inserted" for the new node */
      child_path = gtk_tree_model_get_path (GTK_TREE_MODEL (model), &child_iter);
      gtk_tree_model_row_inserted (GTK_TREE_MODEL (model), child_path, &child_iter);
      gtk_tree_path_free (child_path);
    }

  /* Add to lookup table */
  g_hash_table_insert (model->subdirs, file, child_node);
}



static void
_thunar_tree_model_node_check_empty_job_finished (ThunarTreeModel *model,
                                                  ThunarJob       *job)
{
  gpointer       thunar_file, value;
  GHashTableIter iter_map;
  gboolean      *is_empty;

  _thunar_return_if_fail (THUNAR_IS_TREE_MODEL (model));
  _thunar_return_if_fail (THUNAR_IS_JOB (job));

  /* Note: This method will be called whenever the job finsihed. No matter if it finished sucesfully or was aborted in some way */

  if (model->check_empty_job != NULL)
    {
      g_object_unref (model->check_empty_job);
      model->check_empty_job = NULL;
    }

  g_hash_table_iter_init (&iter_map, model->files_for_empty_check);
  while (g_hash_table_iter_next (&iter_map, &thunar_file, &value))
    {
      GNode               *node;
      ThunarTreeModelItem *item;

      is_empty = (gboolean *) value;
      node = g_hash_table_lookup (model->subdirs, thunar_file);

      if (node == NULL)
        continue;

      item = THUNAR_TREE_MODEL_ITEM (node->data);

      if (*is_empty)
        {
          item->can_expand = can_expand_no;
          continue;
        }

      item->can_expand = can_expand_yes;

      /* No dummy child and no files added yet */
      if (!G_NODE_HAS_DUMMY (node) && g_node_n_children (node) == 0)
        thunar_tree_model_node_insert_dummy (node, model);
    }

  /* cleanup hashtable */
  g_hash_table_remove_all (model->files_for_empty_check);
}



/**
 * thunar_tree_model_update_expand_arrows:
 * @model : a #ThunarTreeModel
 * @force : force an update, even if nodes already have expand states set
 *
 * Updates the expand state for nodes which have an unknown expand state
 *
 * Returns %FALSE if a job is still running, %TRUE otherwise
 **/
gboolean
thunar_tree_model_update_expand_arrows (ThunarTreeModel *model,
                                        GList           *files,
                                        gboolean         force)
{
  /* If the job is still running, inform the caller on that */
  if (G_UNLIKELY (model->check_empty_job != NULL))
    return FALSE;

  for (GList *lp = files; lp != NULL; lp = lp->next)
    {
      ThunarFile          *file = lp->data;
      GNode               *node;
      ThunarTreeModelItem *item;

      /* only readable directories are relevant here */
      if (!thunar_file_is_directory (file) || !thunar_file_is_readable (file))
        continue;

      node = g_hash_table_lookup (model->subdirs, file);

      if (node == NULL)
        continue;

      item = THUNAR_TREE_MODEL_ITEM (node->data);

      /* only load 'can_expand' for nodes which do not yet have a value for it */
      if (!force && (item->can_expand == can_expand_yes || item->can_expand == can_expand_no))
        continue;

      item->can_expand = can_expand_loading;

      /* actually it should not be possible that we alreay have that file */
      if (g_hash_table_contains (model->files_for_empty_check, lp->data))
        continue;

      gboolean *is_empty = g_new (gboolean, 1);
      *is_empty = TRUE;

      g_hash_table_insert (model->files_for_empty_check, g_object_ref (lp->data), is_empty);
    }

  /* Dont start a job if there is nothing to do */
  if (g_hash_table_size (model->files_for_empty_check) == 0)
    return TRUE;

  /* start a new job */
  model->check_empty_job = thunar_io_jobs_check_empty (model->files_for_empty_check, TRUE, model->show_hidden);
  g_signal_connect_swapped (model->check_empty_job, "finished", G_CALLBACK (_thunar_tree_model_node_check_empty_job_finished), model);

  thunar_job_launch (THUNAR_JOB (model->check_empty_job));

  return TRUE;
}



gboolean
thunar_tree_model_is_node_loaded (ThunarTreeModel *model,
                                  GNode           *node)
{
  return !G_NODE_HAS_DUMMY (node);
}



static gboolean
thunar_tree_model_is_file_visible (ThunarTreeModel *model, ThunarFile *file)
{
  _thunar_return_val_if_fail (THUNAR_IS_TREE_MODEL (model), FALSE);

  /* Note: File can be NULL for nodes which only have a ThunarDevice .. these always are shown */
  if (file == NULL)
    return TRUE;

  /* If we are supposed to show all files, no file will be hidden */
  if (model->show_hidden)
    return TRUE;

  /* Display all hidden files that are ancestors of the current directory .. otherwise it is not possible to open+select such a path */
  if (model->current_directory != NULL && thunar_file_is_ancestor (model->current_directory, file))
    return TRUE;

  /* The current directory is always shown, even when hidden */
  if (model->current_directory == file)
    return TRUE;

  if (thunar_file_is_hidden (file))
    return FALSE;

  return TRUE;
}
