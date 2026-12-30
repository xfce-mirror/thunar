/* vi:set et ai sw=2 sts=2 ts=2: */
/*-
 * Copyright (c) 2025 The Xfce Development Team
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

#include "thunar/thunar-context-menu-order-model.h"

#include "thunar-uca/thunar-uca-model.h"
#include "thunar/thunar-action-manager.h"
#include "thunar/thunar-details-view.h"
#include "thunar/thunar-preferences.h"
#include "thunar/thunar-private.h"
#include "thunar/thunar-standard-view.h"
#include "thunar/thunar-util.h"
#include "thunar/thunar-window.h"

#include <libxfce4util/libxfce4util.h>
#include <xfconf/xfconf.h>



struct _ThunarContextMenuOrderModelClass
{
  GObjectClass __parent__;
};

struct _ThunarContextMenuOrderModel
{
  GObject __parent__;

  ThunarPreferences *preferences;

  /* list of ThunarContextMenuOrderModelItem* in the order set by the user */
  GList *items;

  /* table(gchar* => ThunarContextMenuOrderModelItem*) for storing menu item prototypes, from which items are then
   * created in the thunar_context_menu_order_model_new_item_from_prototype() */
  GHashTable *prototypes_table;

  ThunarUcaModel *uca_model;

  /* index for inserting the list of unrecognized plugin actions */
  gint plugin_actions_position;
};

enum
{
  CHANGED,
  N_SIGNALS,
};



static gint signals[N_SIGNALS];


static void
thunar_context_menu_order_model_init_prototypes_table (ThunarContextMenuOrderModel *order_model);

static void
thunar_context_menu_order_model_finalize (GObject *object);

static void
thunar_context_menu_order_model_save (ThunarContextMenuOrderModel *order_model);

static GList *
thunar_context_menu_order_model_get_plugin_actions (void);

static GList *
thunar_context_menu_order_model_get_items_default_order (ThunarContextMenuOrderModel *order_model);

static void
thunar_context_menu_order_model_remove_uca_item (ThunarContextMenuOrderModel     *order_model,
                                                 ThunarContextMenuOrderModelItem *item);

static ThunarContextMenuOrderModelItem *
thunar_context_menu_order_model_new_item_from_prototype (ThunarContextMenuOrderModel *order_model,
                                                         const gchar                 *id);

static void
thunar_context_menu_order_model_set_plugin_actions_position (ThunarContextMenuOrderModel *order_model);

static ThunarContextMenuOrderModelItem *
thunar_context_menu_order_model_item_new (const gchar *id,
                                          gboolean     visibility);

static void
thunar_context_menu_order_model_item_free (ThunarContextMenuOrderModelItem *item);



G_DEFINE_TYPE (ThunarContextMenuOrderModel, thunar_context_menu_order_model, G_TYPE_OBJECT)



static void
thunar_context_menu_order_model_class_init (ThunarContextMenuOrderModelClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = thunar_context_menu_order_model_finalize;

  signals[CHANGED] = g_signal_new ("changed",
                                   G_TYPE_FROM_CLASS (object_class),
                                   G_SIGNAL_RUN_LAST,
                                   0,
                                   NULL, NULL,
                                   NULL,
                                   G_TYPE_NONE, 0);
}



static void
thunar_context_menu_order_model_init (ThunarContextMenuOrderModel *order_model)
{
  order_model->preferences = thunar_preferences_get ();

  thunar_context_menu_order_model_init_prototypes_table (order_model);

  thunar_context_menu_order_model_load (order_model);

  order_model->uca_model = thunar_uca_model_get_default ();
  g_signal_connect_swapped (order_model->uca_model, "saved", G_CALLBACK (thunar_context_menu_order_model_load), order_model);
}



static void
thunar_context_menu_order_model_init_prototypes_table (ThunarContextMenuOrderModel *order_model)
{
  GList                           *items = NULL;
  ThunarContextMenuOrderModelItem *item;

  /* separator */
  item = thunar_context_menu_order_model_item_new ("separator", TRUE);
  item->name = g_strdup (_("--- Separator ---"));
  item->removable = TRUE;
  items = g_list_append (items, item);

  /* Thunar menu items */
  items = g_list_concat (items, thunar_action_manager_get_right_click_context_menu_items ());
  items = g_list_concat (items, thunar_standard_view_get_right_click_context_menu_items ());
  items = g_list_concat (items, thunar_details_view_get_right_click_context_menu_items ());
  items = g_list_concat (items, thunar_window_get_right_click_context_menu_items ());

  /* filling the table */
  order_model->prototypes_table = g_hash_table_new_full (g_str_hash,
                                                         g_str_equal,
                                                         g_free,
                                                         (GDestroyNotify) thunar_context_menu_order_model_item_free);
  for (GList *l = items; l != NULL; l = l->next)
    {
      item = l->data;

#ifndef NDEBUG
      if (g_hash_table_contains (order_model->prototypes_table, item->id))
        g_warning ("Rewriting id=\"%s\" in the menu item prototype table", item->id);
#endif /* !NDEBUG */

      g_hash_table_insert (order_model->prototypes_table, g_strdup (item->id), item);

      /* "delete" visibility depends on trash support by default */
      if (g_strcmp0 (item->id, "delete") == 0)
        item->visibility = !thunar_g_vfs_is_uri_scheme_supported ("trash");
    }
  g_list_free (items);
}



static void
thunar_context_menu_order_model_finalize (GObject *object)
{
  ThunarContextMenuOrderModel *order_model = THUNAR_CONTEXT_MENU_ORDER_MODEL (object);

  g_object_unref (order_model->preferences);

  g_hash_table_unref (order_model->prototypes_table);

  if (order_model->items != NULL)
    g_list_free_full (order_model->items, (GDestroyNotify) thunar_context_menu_order_model_item_free);

  g_signal_handlers_disconnect_by_data (order_model->uca_model, order_model);
  g_object_unref (order_model->uca_model);

  G_OBJECT_CLASS (thunar_context_menu_order_model_parent_class)->finalize (object);
}



/**
 * thunar_context_menu_order_model_save_order_in_uca:
 * @order_model: a #ThunarContextMenuOrderModel
 *
 * Preserves the order of UCA actions in UcaModel; this order is useful only for users of
 * thunarx that are external to Thunar, such as xfdesktop.
 */
static void
thunar_context_menu_order_model_save_order_in_uca (ThunarContextMenuOrderModel *order_model)
{
  gint order_position = 0;

  g_signal_handlers_block_by_func (order_model->uca_model, thunar_context_menu_order_model_load, order_model);
  for (GList *l = order_model->items; l != NULL; l = l->next)
    {
      ThunarContextMenuOrderModelItem *item = l->data;

      /* UCA? */
      if (thunar_is_uca_action_id (item->id))
        {
          const gchar *unique_id = thunar_get_unqiue_id_from_uca_action_id (item->id);
          GtkTreeIter  iter;

          /* Let's move the element within UcaModel so that it matches the order in ThunarContextMenuOrderModel */
          if (thunar_uca_model_get_iter_by_unique_id (order_model->uca_model, &iter, unique_id))
            {
              gint source = xfce_item_list_model_get_index (XFCE_ITEM_LIST_MODEL (order_model->uca_model), &iter);

              xfce_item_list_model_move (XFCE_ITEM_LIST_MODEL (order_model->uca_model), source, order_position);
              ++order_position;
            }
        }
    }

  thunar_uca_model_save (order_model->uca_model, NULL);
  g_signal_handlers_unblock_by_func (order_model->uca_model, thunar_context_menu_order_model_load, order_model);
}



static void
thunar_context_menu_order_model_save (ThunarContextMenuOrderModel *order_model)
{
  GString *content = g_string_new (NULL);

  for (GList *l = order_model->items; l != NULL; l = l->next)
    {
      ThunarContextMenuOrderModelItem *item = l->data;

      if (l != order_model->items)
        g_string_append_c (content, ',');

      g_string_append_printf (content, "%s:%d", item->id, (gint) item->visibility);
    }

  g_object_set (order_model->preferences, "last-context-menu-items", content->str, NULL);
  g_string_free (content, TRUE);

  /* Save the order in ThunarUcaModel */
  thunar_context_menu_order_model_save_order_in_uca (order_model);
}



static GList *
thunar_context_menu_order_model_get_plugin_actions (void)
{
  ThunarxProviderFactory *provider_factory = thunarx_provider_factory_get_default ();
  GList                  *providers = thunarx_provider_factory_list_providers (provider_factory, THUNARX_TYPE_MENU_PROVIDER);
  GList                  *plugin_actions = NULL;

  g_object_unref (provider_factory);
  for (GList *provider = providers; provider != NULL; provider = provider->next)
    {
      GList *provider_items = thunarx_menu_provider_get_all_right_click_menu_items (provider->data);
      for (GList *provider_item = provider_items; provider_item != NULL; provider_item = provider_item->next)
        {
          ThunarxMenuItem                 *provider_menu_item = provider_item->data;
          gchar                           *plugin_action_id = NULL;
          gchar                           *name = NULL;
          gchar                           *icon = NULL;
          gchar                           *tooltip = NULL;
          gchar                           *submenu = NULL;
          gchar                           *id = NULL;
          ThunarContextMenuOrderModelItem *item = NULL;

          g_object_get (provider_menu_item,
                        "name", &plugin_action_id,
                        "label", &name,
                        "icon", &icon,
                        "tooltip", &tooltip,
                        NULL);

          submenu = g_object_get_data (G_OBJECT (provider_menu_item), "submenu");

          if (plugin_action_id != NULL)
            {
              id = thunar_normalize_plugin_action_id (plugin_action_id);

              item = thunar_context_menu_order_model_item_new (id, TRUE);
              item->name = g_strdup (name);
              item->icon = g_strdup (icon);
              item->tooltip = g_strdup (tooltip);
              item->submenu = g_strdup (submenu);

              if (thunar_is_uca_action_id (id))
                item->removable = TRUE;

              plugin_actions = g_list_append (plugin_actions, item);
            }

          g_free (plugin_action_id);
          g_free (name);
          g_free (icon);
          g_free (tooltip);
          g_free (id);
        }
      g_list_free_full (provider_items, g_object_unref);
    }
  g_list_free_full (providers, g_object_unref);

  return plugin_actions;
}



static GList *
thunar_context_menu_order_model_get_items_default_order (ThunarContextMenuOrderModel *order_model)
{
  GList *default_items = NULL;

#define ITEM(id) default_items = g_list_append (default_items, thunar_context_menu_order_model_new_item_from_prototype (order_model, id))
#define SEPARATOR ITEM ("separator");

  ITEM ("create-folder");
  ITEM ("create-document");

  SEPARATOR;

  ITEM ("execute");

  SEPARATOR;

  ITEM ("edit-launcher");
  ITEM ("open");
  ITEM ("open-in-new-tab");
  ITEM ("open-in-new-window");

  SEPARATOR;

  ITEM ("open-with-other");

  SEPARATOR;

  ITEM ("set-default-app");

  SEPARATOR;

  ITEM ("open-location");

  SEPARATOR;

  ITEM ("sendto-menu");

  SEPARATOR;

  ITEM ("cut");
  ITEM ("copy");
  ITEM ("paste-into-folder");
  ITEM ("paste");
  ITEM ("paste-link");

  SEPARATOR;

  ITEM ("move-to-trash");
  ITEM ("delete");
  ITEM ("empty-trash");

  SEPARATOR;

  ITEM ("duplicate");
  ITEM ("make-link");
  ITEM ("rename");

  SEPARATOR;

  ITEM ("restore");
  ITEM ("restore-show");
  ITEM ("remove-from-recent");

  SEPARATOR;

  /* plugin actions that are not received here will be considered unrecognized plugin actions */
  default_items = g_list_concat (default_items, thunar_context_menu_order_model_get_plugin_actions ());

  SEPARATOR;

  ITEM ("arrange-items-menu");
  ITEM ("configure-columns");
  ITEM ("expandable-folders");

  SEPARATOR;

  ITEM ("mount");
  ITEM ("unmount");
  ITEM ("eject");

  SEPARATOR;

  ITEM ("zoom-in");
  ITEM ("zoom-out");
  ITEM ("zoom-reset");

  SEPARATOR;

  ITEM ("properties");

#undef ITEM
#undef SEPARATOR

  /* null in the list can only appear because of a bug, but a broken menu is better than a segfault */
  default_items = g_list_remove_all (default_items, NULL);

  return default_items;
}



static void
thunar_context_menu_order_model_remove_uca_item (ThunarContextMenuOrderModel     *order_model,
                                                 ThunarContextMenuOrderModelItem *item)
{
  ThunarUcaModel *uca_model = thunar_uca_model_get_default ();
  const gchar    *unique_id = thunar_get_unqiue_id_from_uca_action_id (item->id);
  GtkTreeIter     iter;

  g_signal_handlers_block_by_func (order_model->uca_model, thunar_context_menu_order_model_load, order_model);
  if (thunar_uca_model_get_iter_by_unique_id (uca_model, &iter, unique_id))
    {
      gint index = xfce_item_list_model_get_index (XFCE_ITEM_LIST_MODEL (uca_model), &iter);

      /* remove from uca_model */
      xfce_item_list_model_remove (XFCE_ITEM_LIST_MODEL (uca_model), index);

      /* remove from order_model */
      order_model->items = g_list_remove (order_model->items, item);
      thunar_context_menu_order_model_item_free (item);

      /* save */
      thunar_uca_model_save (uca_model, NULL);
    }
  g_signal_handlers_unblock_by_func (order_model->uca_model, thunar_context_menu_order_model_load, order_model);

  /* cleanup */
  g_object_unref (uca_model);
}



static ThunarContextMenuOrderModelItem *
thunar_context_menu_order_model_new_item_from_prototype (ThunarContextMenuOrderModel *order_model,
                                                         const gchar                 *id)
{
  ThunarContextMenuOrderModelItem *prototype, *item;

  _thunar_return_val_if_fail (id != NULL, NULL);

  prototype = g_hash_table_lookup (order_model->prototypes_table, id);
  if (prototype == NULL)
    {
      g_warning ("Prototype of menu item with id=%s not found", id);
      return NULL;
    }

  item = thunar_context_menu_order_model_item_new (prototype->id, prototype->visibility);
  item->icon = g_strdup (prototype->icon);
  item->name = g_strdup (prototype->name);
  item->tooltip = g_strdup (prototype->tooltip);
  item->removable = prototype->removable;
  return item;
}



static void
thunar_context_menu_order_model_set_plugin_actions_position (ThunarContextMenuOrderModel *order_model)
{
  gint l_index = 0;

  /* find the last plugin action and set order_model->plugin_actions_position */
  order_model->plugin_actions_position = g_list_length (order_model->items); /* the default index points to the end */
  for (GList *l = order_model->items; l != NULL; l = l->next, ++l_index)
    {
      ThunarContextMenuOrderModelItem *item = l->data;

      if (thunar_is_plugin_action_id (item->id))
        order_model->plugin_actions_position = l_index + 1;
    }
}



static ThunarContextMenuOrderModelItem *
thunar_context_menu_order_model_item_new (const gchar *id,
                                          gboolean     visibility)
{
  ThunarContextMenuOrderModelItem *item;

  item = g_new0 (ThunarContextMenuOrderModelItem, 1);
  item->id = g_strdup (id);
  item->visibility = visibility;

  return item;
}



static void
thunar_context_menu_order_model_item_free (ThunarContextMenuOrderModelItem *item)
{
  if (item == NULL)
    return;

  g_free (item->id);
  g_free (item->name);
  g_free (item->icon);
  g_free (item->tooltip);
  g_free (item->submenu);
  g_free (item);
}



static ThunarContextMenuOrderModelDrawItem *
thunar_context_menu_order_model_draw_item_new (const gchar *id,
                                               gboolean     visibility)
{
  ThunarContextMenuOrderModelDrawItem *item = g_new0 (ThunarContextMenuOrderModelDrawItem, 1);

  item->id = g_strdup (id);
  item->visibility = visibility;

  return item;
}



ThunarContextMenuOrderModel *
thunar_context_menu_order_model_get_default (void)
{
  static ThunarContextMenuOrderModel *order_model = NULL;

  if (G_UNLIKELY (order_model == NULL))
    {
      order_model = g_object_new (THUNAR_TYPE_CONTEXT_MENU_ORDER_MODEL, NULL);
      g_object_add_weak_pointer (G_OBJECT (order_model), (gpointer) &order_model);
    }
  else
    {
      g_object_ref (G_OBJECT (order_model));
    }

  return order_model;
}



GList *
thunar_context_menu_order_model_get_items (ThunarContextMenuOrderModel *order_model)
{
  _thunar_return_val_if_fail (THUNAR_IS_CONTEXT_MENU_ORDER_MODEL (order_model), NULL);

  return g_list_copy (order_model->items);
}



/**
 * thunar_context_menu_order_model_get_draw_items:
 * @order_model: a #ThunarContextMenuOrderModel
 *
 * This function is similar to thunar_context_menu_order_model_get_items(), but it returns items that contain only
 * the information necessary for displaying the menu; furthermore, in addition to standard items, it includes
 * top-level submenus, which is useful specifically when rendering the menu.
 *
 * Returns: Returns items that serve as auxiliaries for rendering the menu
 */
GList *
thunar_context_menu_order_model_get_draw_items (ThunarContextMenuOrderModel *order_model)
{
  GList *items = NULL;

  _thunar_return_val_if_fail (THUNAR_IS_CONTEXT_MENU_ORDER_MODEL (order_model), NULL);

  for (GList *l = order_model->items; l != NULL; l = l->next)
    {
      ThunarContextMenuOrderModelItem *item = l->data;

      /* Is this a visible item with a submenu? If so, we add an additional, unique item to the items list,
       * with an id generated based on the first folder in the submenu path */
      if (item->visibility && item->submenu != NULL)
        {
          gchar   *root_end = strchr (item->submenu, '/');
          gsize    root_size = strlen (item->submenu);
          gchar   *item_id;
          gboolean already_added = FALSE;

          if (root_end != NULL)
            {
              root_size = root_end - item->submenu;
            }

          item_id = g_strdup_printf ("plugin-action-%.*s", (gint) root_size, item->submenu);

          /* Do not add an item with the same id twice */
          for (GList *lj = items; lj != NULL; lj = lj->next)
            {
              ThunarContextMenuOrderModelDrawItem *draw_item = lj->data;

              if (g_strcmp0 (draw_item->id, item_id) == 0)
                {
                  already_added = TRUE;
                  break;
                }
            }
          if (!already_added)
            items = g_list_append (items, thunar_context_menu_order_model_draw_item_new (item_id, TRUE));

          g_free (item_id);
        }

      /* Create an item from order_model->items */
      items = g_list_append (items, thunar_context_menu_order_model_draw_item_new (item->id, item->visibility));
    }

  return items;
}



void
thunar_context_menu_order_model_move (ThunarContextMenuOrderModel *order_model,
                                      gint                         source_index,
                                      gint                         dest_index)
{
  GList *link, *dest_sibling;

  _thunar_return_if_fail (THUNAR_IS_CONTEXT_MENU_ORDER_MODEL (order_model));
  _thunar_return_if_fail (source_index >= 0 && source_index < (gint) g_list_length (order_model->items));
  _thunar_return_if_fail (dest_index >= 0 && dest_index < (gint) g_list_length (order_model->items));

  if (source_index == dest_index)
    return;

  link = g_list_nth (order_model->items, source_index);
  order_model->items = g_list_remove_link (order_model->items, link);
  dest_sibling = g_list_nth (order_model->items, dest_index);
  order_model->items = g_list_insert_before_link (order_model->items, dest_sibling, link);

  thunar_context_menu_order_model_set_plugin_actions_position (order_model);
  thunar_context_menu_order_model_save (order_model);
  g_signal_emit (order_model, signals[CHANGED], 0);
}



void
thunar_context_menu_order_model_set_visibility (ThunarContextMenuOrderModel *order_model,
                                                gint                         index,
                                                gboolean                     visibility)
{
  ThunarContextMenuOrderModelItem *item;

  _thunar_return_if_fail (THUNAR_IS_CONTEXT_MENU_ORDER_MODEL (order_model));
  _thunar_return_if_fail (index >= 0 && index < (gint) g_list_length (order_model->items));

  item = g_list_nth_data (order_model->items, index);
  item->visibility = visibility;

  thunar_context_menu_order_model_save (order_model);
  g_signal_emit (order_model, signals[CHANGED], 0);
}



void
thunar_context_menu_order_model_reset (ThunarContextMenuOrderModel *order_model)
{
  g_clear_list (&order_model->items, (GDestroyNotify) thunar_context_menu_order_model_item_free);

  order_model->items = thunar_context_menu_order_model_get_items_default_order (order_model);

  thunar_context_menu_order_model_set_plugin_actions_position (order_model);
  thunar_context_menu_order_model_save (order_model);
  g_signal_emit (order_model, signals[CHANGED], 0);
}



/**
 * thunar_context_menu_order_model_remove_items:
 * @order_model : a #ThunarContextMenuOrderModel
 * @indexes     : array of item indices sorted in ascending order
 * @n_indexes   : number of indices
 *
 * Removes multiple items in a single call and emits the "changed" signal once.
 */
void
thunar_context_menu_order_model_remove_items (ThunarContextMenuOrderModel *order_model,
                                              const gint                  *indexes,
                                              gint                         n_indexes)
{
  _thunar_return_if_fail (THUNAR_IS_CONTEXT_MENU_ORDER_MODEL (order_model));
  _thunar_return_if_fail (n_indexes >= 0);
  _thunar_return_if_fail (n_indexes == 0 || (n_indexes > 0 && indexes != NULL));

  if (n_indexes == 0)
    return;

  /* indexes are always in ascending order, so by deleting in reverse order, we don't have to worry about
   * index invalidation */
  for (gint i = n_indexes - 1; i >= 0; --i)
    {
      gint                             index = indexes[i];
      GList                           *link;
      ThunarContextMenuOrderModelItem *item;

#ifndef NDEBUG
      if (index < 0 || index >= (gint) g_list_length (order_model->items))
        {
          g_warning ("Attempt to delete an item at a non-existent index");
          continue;
        }
#endif /* !NDEBUG */

      link = g_list_nth (order_model->items, index);
      item = link->data;

      if (!item->removable)
        {
          g_warning ("Attempt to remove an unremovable item");
          continue;
        }

      if (g_strcmp0 (item->id, "separator") == 0)
        {
          thunar_context_menu_order_model_item_free (item);
          order_model->items = g_list_delete_link (order_model->items, link);
        }
      else if (thunar_is_uca_action_id (item->id))
        {
          thunar_context_menu_order_model_remove_uca_item (order_model, item);
        }
    }

  thunar_context_menu_order_model_set_plugin_actions_position (order_model);
  thunar_context_menu_order_model_save (order_model);
  g_signal_emit (order_model, signals[CHANGED], 0);
}



gint
thunar_context_menu_order_model_insert_separator (ThunarContextMenuOrderModel *order_model,
                                                  gint                         index)
{
  ThunarContextMenuOrderModelItem *item;

  _thunar_return_val_if_fail (THUNAR_IS_CONTEXT_MENU_ORDER_MODEL (order_model), -1);

  if (index < 0 || index >= (gint) g_list_length (order_model->items))
    index = g_list_length (order_model->items);

  item = thunar_context_menu_order_model_new_item_from_prototype (order_model, "separator");
  if (item == NULL)
    return -1;

  order_model->items = g_list_insert (order_model->items, item, index);

  thunar_context_menu_order_model_set_plugin_actions_position (order_model);
  thunar_context_menu_order_model_save (order_model);
  g_signal_emit (order_model, signals[CHANGED], 0);

  return index;
}



/**
 * thunar_context_menu_order_model_load:
 * @order_model : a #ThunarContextMenuOrderModel
 *
 * Loads the model from a file and also adds current menu items from plugins.
 */
void
thunar_context_menu_order_model_load (ThunarContextMenuOrderModel *order_model)
{
  GList *items_default_order = thunar_context_menu_order_model_get_items_default_order (order_model);
  gchar *content = NULL;

  /* clearing previous data */
  g_clear_list (&order_model->items, (GDestroyNotify) thunar_context_menu_order_model_item_free);

  g_object_get (order_model->preferences, "last-context-menu-items", &content, NULL);
  if (content != NULL)
    {
      gchar **items = g_strsplit (content, ",", -1);

      /* if the config value is set, then read the list of items in a loop */
      for (gint i = 0; items[i] != NULL; ++i)
        {
          /* "item_data" now stores the pair [item_id, visibility] */
          gchar  **item_data = g_strsplit (items[i], ":", -1);
          gboolean visibility = FALSE;

          if (item_data[0] != NULL)
            visibility = g_strcmp0 (item_data[1], "0") != 0;

          if (g_strcmp0 ("separator", item_data[0]) == 0)
            {
              /* if a separator is encountered, then simply create it */
              ThunarContextMenuOrderModelItem *item = thunar_context_menu_order_model_new_item_from_prototype (order_model, "separator");

              if (item == NULL)
                {
                  g_warning ("Failed to create separator");
                }
              else
                {
                  item->visibility = visibility;
                  order_model->items = g_list_append (order_model->items, item);
                }
            }
          else
            {
              gboolean added = FALSE;

              /* if a menu item is encountered, it must be removed from items_default_order and placed in the specified position */
              for (GList *l = items_default_order; l != NULL; l = l->next)
                {
                  ThunarContextMenuOrderModelItem *item = l->data;

                  if (g_strcmp0 (item->id, item_data[0]) == 0)
                    {
                      item->visibility = visibility;
                      order_model->items = g_list_append (order_model->items, l->data);
                      items_default_order = g_list_remove (items_default_order, l->data);
                      added = TRUE;
                      break;
                    }
                }

              if (!added && item_data[0] != NULL && !thunar_is_plugin_action_id (item_data[0]))
                g_warning ("Could not add menu item \"%s\" because the item is not in the list of default items", item_data[0]);
            }

          g_strfreev (item_data);
        }

      g_strfreev (items);
      g_free (content);
    }
  else /* content == NULL, no xfconf value found  */
    {
      XfconfChannel *channel = xfconf_channel_get ("thunar");

      /* if the configuration value is not specified, the standard order of items is used */
      order_model->items = g_steal_pointer (&items_default_order);

      /* Migrate legacy "/misc-show-delete-action" property if present (code to be dropped after xfce 4.24 was released)*/
      if (channel != NULL && xfconf_channel_has_property (channel, "/misc-show-delete-action"))
        {
          gboolean show_delete = xfconf_channel_get_bool (channel, "/misc-show-delete-action", !thunar_g_vfs_is_uri_scheme_supported ("trash"));

          for (GList *l = order_model->items; l != NULL; l = l->next)
            {
              ThunarContextMenuOrderModelItem *item = l->data;

              if (g_strcmp0 (item->id, "delete") == 0)
                {
                  item->visibility = show_delete;
                  break;
                }
            }
        }
    }

  if (items_default_order != NULL)
    {
      /* need to process the remaining default items that were not removed when reading the config value */
      GList *new_plugin_actions = NULL;
      GList *new_items = NULL;

      /* search for menu items of plugin actions that were not specified in the config but have appeared now */
      for (GList *l = items_default_order, *lnext; l != NULL; l = lnext)
        {
          ThunarContextMenuOrderModelItem *item = l->data;

          lnext = l->next;
          if (thunar_is_plugin_action_id (item->id))
            {
              new_plugin_actions = g_list_append (new_plugin_actions, item);
              items_default_order = g_list_remove (items_default_order, item);
            }
        }

      if (new_plugin_actions != NULL)
        {
          gint last_plugin_action_index = -1;
          gint li_index = 0;

          /* if there are new user actions, place them at the end of the list of current user actions, or simply at
           * the end of the items */
          for (GList *li = order_model->items; li != NULL; li = li->next, ++li_index)
            {
              ThunarContextMenuOrderModelItem *item = li->data;

              if (thunar_is_plugin_action_id (item->id))
                last_plugin_action_index = li_index + 1;
            }
          if (last_plugin_action_index == -1)
            last_plugin_action_index = g_list_length (order_model->items);

          /* inserting all new actions at the found position */
          while (new_plugin_actions != NULL)
            {
              order_model->items = g_list_insert (order_model->items, new_plugin_actions->data, last_plugin_action_index++);
              new_plugin_actions = g_list_delete_link (new_plugin_actions, new_plugin_actions);
            }
        }

      /* if the items_default_order list contains items that are not in the config, it means that they appeared in the
       * new version of thunar, and they can be added to the end and hidden */
      for (GList *l = items_default_order; l != NULL; l = l->next)
        {
          ThunarContextMenuOrderModelItem *item = l->data;

          /* since it is impossible to know whether a separator is a new or removed standard item,
           * we simply will not add them */
          if (g_strcmp0 (item->id, "separator") != 0)
            {
              item->visibility = FALSE;
              new_items = g_list_append (new_items, item);
            }
        }
      for (GList *l = new_items; l != NULL; l = l->next)
        {
          ThunarContextMenuOrderModelItem *item = l->data;

          order_model->items = g_list_append (order_model->items, item);
          items_default_order = g_list_remove (items_default_order, item);
        }

      /* only menu item separators could remain */
      g_list_free_full (items_default_order, (GDestroyNotify) thunar_context_menu_order_model_item_free);
    }

  thunar_context_menu_order_model_set_plugin_actions_position (order_model);

  /* signal */
  g_signal_emit (order_model, signals[CHANGED], 0);
}



/**
 * thunar_context_menu_order_model_get_plugin_actions_position:
 * @order_model : a #ThunarContextMenuOrderModel
 *
 * Returns the index in the list of items for inserting unrecognized plugin actions. Not all plugin actions can be known
 * in advance, so it is necessary to specify the index where unrecognized plugin actions will be inserted when building
 * the context menu.
 *
 * Returns: Index for inserting unrecognized plugin actions
 */
gint
thunar_context_menu_order_model_get_plugin_actions_position (ThunarContextMenuOrderModel *order_model)
{
  g_return_val_if_fail (THUNAR_IS_CONTEXT_MENU_ORDER_MODEL (order_model), -1);

  return order_model->plugin_actions_position;
}



ThunarContextMenuOrderModelItem *
thunar_context_menu_order_model_item_new_from_entry (const XfceGtkActionEntry *entry)
{
  ThunarContextMenuOrderModelItem *item;
  GString                         *name;

  _thunar_return_val_if_fail (entry != NULL, NULL);

  if (entry->accel_path == NULL)
    {
      g_warning ("XfceGtkActionEntry with id=%u does not have an accel_path", entry->id);
      return NULL;
    }

  item = g_new0 (ThunarContextMenuOrderModelItem, 1);
  item->id = thunar_util_accel_path_to_id (entry->accel_path);
  item->icon = g_strdup (entry->menu_item_icon_name);

  name = g_string_new (entry->menu_item_label_text);
  g_string_replace (name, "_", "", 1);
  item->name = g_strdup (name->str);
  g_string_free (name, TRUE);

  item->tooltip = g_strdup (entry->menu_item_tooltip_text);
  item->visibility = TRUE;
  item->removable = FALSE;

  return item;
}



GList *
thunar_context_menu_order_model_item_new_list_from_entries (const XfceGtkActionEntry *entries,
                                                            guint                     n_entries,
                                                            const guint              *ids_of_entries,
                                                            guint                     n_ids_of_entries)
{
  GList *items = NULL;

  for (guint i = 0; i < n_ids_of_entries; ++i)
    {
      const XfceGtkActionEntry        *entry = xfce_gtk_get_action_entry_by_id (entries, n_entries, ids_of_entries[i]);
      ThunarContextMenuOrderModelItem *item = thunar_context_menu_order_model_item_new_from_entry (entry);

      if (item != NULL)
        items = g_list_append (items, item);
    }

  return items;
}



/**
 * thunar_context_menu_item_set_id_by_entry:
 * @menu_item : the #GtkWidget for which the identifier will be set
 * @entry     : the #XfceGtkActionEntry from which the ID will be extracted
 *
 * Sets the menu item id based on the accel_path. For more information about id, see the
 * description of #ThunarContextMenuOrderModel.
 */
void
thunar_context_menu_item_set_id_by_entry (GtkWidget                *menu_item,
                                          const XfceGtkActionEntry *entry)
{
  _thunar_return_if_fail (menu_item != NULL);
  _thunar_return_if_fail (entry != NULL);

  if (entry->accel_path != NULL)
    {
      gchar *id = thunar_util_accel_path_to_id (entry->accel_path);

      if (id != NULL)
        g_object_set_data_full (G_OBJECT (menu_item), "id", g_strdup (id), g_free);

      g_free (id);
    }
}



void
thunar_context_menu_order_model_draw_item_free (ThunarContextMenuOrderModelDrawItem *item)
{
  if (item == NULL)
    return;

  g_free (item->id);
  g_free (item);
}
