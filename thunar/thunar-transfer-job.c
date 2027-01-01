/* vi:set et ai sw=2 sts=2 ts=2: */
/*-
 * Copyright (c) 2005-2007 Benedikt Meurer <benny@xfce.org>
 * Copyright (c) 2009-2011 Jannis Pohlmann <jannis@xfce.org>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of
 * the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program; if not, write to the Free
 * Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301, USA.
 */

#include "thunar/thunar-application.h"
#include "thunar/thunar-gio-extensions.h"
#include "thunar/thunar-io-jobs-util.h"
#include "thunar/thunar-io-scan-directory.h"
#include "thunar/thunar-job-operation-history.h"
#include "thunar/thunar-job.h"
#include "thunar/thunar-preferences.h"
#include "thunar/thunar-private.h"
#include "thunar/thunar-thumbnail-cache.h"
#include "thunar/thunar-transfer-job.h"

#include <gio/gio.h>



/* seconds before we show the transfer rate + remaining time */
#define MINIMUM_TRANSFER_TIME (2 * G_USEC_PER_SEC) /* 2 seconds */



/* Property identifiers */
enum
{
  PROP_0,
  PROP_FILE_SIZE_BINARY,
  PROP_PARALLEL_COPY_MODE,
  PROP_TRANSFER_USE_PARTIAL,
  PROP_TRANSFER_VERIFY_FILE,
};



typedef struct _ThunarTransferNode ThunarTransferNode;



static void
thunar_transfer_job_get_property (GObject    *object,
                                  guint       prop_id,
                                  GValue     *value,
                                  GParamSpec *pspec);

static void
thunar_transfer_job_set_property (GObject      *object,
                                  guint         prop_id,
                                  const GValue *value,
                                  GParamSpec   *pspec);

static void
thunar_transfer_job_finalize (GObject *object);
static gboolean
thunar_transfer_job_execute (ThunarJob *job,
                             GError   **error);
static void
thunar_transfer_node_free (gpointer data);
static ThunarTransferNode *
thunar_transfer_job_create_new_node (ThunarTransferJob *job,
                                     GFile             *source_file,
                                     GFileInfo         *source_file_info,
                                     GFile             *target_file);
static void
thunar_transfer_job_update_progress_display (ThunarTransferJob *job,
                                             gboolean           force);
static void
thunar_transfer_job_fill_source_device_info (ThunarTransferJob *transfer_job,
                                             GFile             *file);
static void
thunar_transfer_job_fill_target_device_info (ThunarTransferJob *transfer_job,
                                             GFile             *file);

struct _ThunarTransferJobClass
{
  ThunarJobClass __parent__;
};

struct _ThunarTransferJob
{
  ThunarJob __parent__;

  ThunarTransferJobType type;

  /* List of type ThunarTransferNode */
  GList   *transfer_node_list;
  gchar   *source_device_fs_id;
  gboolean is_source_device_local;
  gchar   *target_device_fs_id;
  gboolean is_target_device_local;

  gint64  start_time;          /* us(microseconds) */
  gint64  last_update_time;    /* us */
  guint64 last_total_progress; /* byte */

  guint64 total_size;     /* byte */
  guint64 total_progress; /* byte */
  guint64 file_progress;  /* byte */
  guint64 transfer_rate;  /* byte/s */

  ThunarPreferences     *preferences;
  gboolean               file_size_binary;
  ThunarParallelCopyMode parallel_copy_mode;
  ThunarUsePartialMode   transfer_use_partial;
  ThunarVerifyFileMode   transfer_verify_file;
};

struct _ThunarTransferNode
{
  GFile     *source_file;
  GFileInfo *source_file_info;
  GFile     *target_file;

  /* List of type <ThunarTransferNode> */
  GList *child_nodes;

  /* Number of fles and directories and total size for the node + children */
  guint   recursive_file_count;
  guint64 recursive_size;

  /* Subfiles for this Node already got collected */
  gboolean subfiles_collected;

  /*
   * Previous response for this transfer node for thunar_job_ask_for_action (or 0, if no nothing was asked yet)
   * It is required to store the response for failover cases in order to dont ask twice for the same file.
   * (e.g. relevant when cop+del is done instead of move)
   */
  ThunarJobResponse ask_for_action_response;
};



G_DEFINE_TYPE (ThunarTransferJob, thunar_transfer_job, THUNAR_TYPE_JOB)



static void
thunar_transfer_job_class_init (ThunarTransferJobClass *klass)
{
  GObjectClass *gobject_class;
  ThunarJobClass *xfcejob_class;

  gobject_class = G_OBJECT_CLASS (klass);
  gobject_class->finalize = thunar_transfer_job_finalize;
  gobject_class->get_property = thunar_transfer_job_get_property;
  gobject_class->set_property = thunar_transfer_job_set_property;

  xfcejob_class = THUNAR_JOB_CLASS (klass);
  xfcejob_class->execute = thunar_transfer_job_execute;

  /**
   * ThunarPropertiesDialog:file_size_binary:
   *
   * Whether the file size should be shown in binary or decimal.
   **/
  g_object_class_install_property (gobject_class,
                                   PROP_FILE_SIZE_BINARY,
                                   g_param_spec_boolean ("file-size-binary",
                                                         "FileSizeBinary",
                                                         NULL,
                                                         TRUE,
                                                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  /**
   * ThunarPropertiesDialog:parallel_copy_mode:
   *
   * Whether to freeze this job if another job is transfering
   * from the same device.
   **/
  g_object_class_install_property (gobject_class,
                                   PROP_PARALLEL_COPY_MODE,
                                   g_param_spec_enum ("parallel-copy-mode",
                                                      "ParallelCopyMode",
                                                      NULL,
                                                      THUNAR_TYPE_PARALLEL_COPY_MODE,
                                                      THUNAR_PARALLEL_COPY_MODE_ONLY_LOCAL,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  /**
   * ThunarPropertiesdialog:transfer_use_partial:
   *
   * Whether to use intermediate file to copy
   **/
  g_object_class_install_property (gobject_class,
                                   PROP_TRANSFER_USE_PARTIAL,
                                   g_param_spec_enum ("transfer-use-partial",
                                                      "TransferUsePartial",
                                                      NULL,
                                                      THUNAR_TYPE_USE_PARTIAL_MODE,
                                                      THUNAR_USE_PARTIAL_MODE_DISABLED,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  /**
   * ThunarPropertiesdialog:transfer_verify_file:
   *
   * Whether to verify copied file contents
   **/
  g_object_class_install_property (gobject_class,
                                   PROP_TRANSFER_VERIFY_FILE,
                                   g_param_spec_enum ("transfer-verify-file",
                                                      "TransferVerifyFile",
                                                      NULL,
                                                      THUNAR_TYPE_VERIFY_FILE_MODE,
                                                      THUNAR_VERIFY_FILE_MODE_DISABLED,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}



static void
thunar_transfer_job_init (ThunarTransferJob *job)
{
  job->preferences = thunar_preferences_get ();
  g_object_bind_property (job->preferences, "misc-file-size-binary",
                          job, "file-size-binary",
                          G_BINDING_SYNC_CREATE);
  g_object_bind_property (job->preferences, "misc-parallel-copy-mode",
                          job, "parallel-copy-mode",
                          G_BINDING_SYNC_CREATE);
  g_object_bind_property (job->preferences, "misc-transfer-use-partial",
                          job, "transfer-use-partial",
                          G_BINDING_SYNC_CREATE);
  g_object_bind_property (job->preferences, "misc-transfer-verify-file",
                          job, "transfer-verify-file",
                          G_BINDING_SYNC_CREATE);

  job->type = 0;
  job->transfer_node_list = NULL;
  job->source_device_fs_id = NULL;
  job->is_source_device_local = FALSE;
  job->target_device_fs_id = NULL;
  job->is_target_device_local = FALSE;
  job->total_size = 0;
  job->total_progress = 0;
  job->file_progress = 0;
  job->last_update_time = 0;
  job->last_total_progress = 0;
  job->transfer_rate = 0;
  job->start_time = 0;
}



static void
thunar_transfer_job_finalize (GObject *object)
{
  ThunarTransferJob *job = THUNAR_TRANSFER_JOB (object);

  g_list_free_full (job->transfer_node_list, thunar_transfer_node_free);

  g_free (job->source_device_fs_id);
  g_free (job->target_device_fs_id);

  g_object_unref (job->preferences);

  (*G_OBJECT_CLASS (thunar_transfer_job_parent_class)->finalize) (object);
}



static void
thunar_transfer_job_get_property (GObject    *object,
                                  guint       prop_id,
                                  GValue     *value,
                                  GParamSpec *pspec)
{
  ThunarTransferJob *job = THUNAR_TRANSFER_JOB (object);

  switch (prop_id)
    {
    case PROP_FILE_SIZE_BINARY:
      g_value_set_boolean (value, job->file_size_binary);
      break;
    case PROP_PARALLEL_COPY_MODE:
      g_value_set_enum (value, job->parallel_copy_mode);
      break;
    case PROP_TRANSFER_USE_PARTIAL:
      g_value_set_enum (value, job->transfer_use_partial);
      break;
    case PROP_TRANSFER_VERIFY_FILE:
      g_value_set_enum (value, job->transfer_verify_file);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}



static void
thunar_transfer_job_set_property (GObject      *object,
                                  guint         prop_id,
                                  const GValue *value,
                                  GParamSpec   *pspec)
{
  ThunarTransferJob *job = THUNAR_TRANSFER_JOB (object);

  switch (prop_id)
    {
    case PROP_FILE_SIZE_BINARY:
      job->file_size_binary = g_value_get_boolean (value);
      break;
    case PROP_PARALLEL_COPY_MODE:
      job->parallel_copy_mode = g_value_get_enum (value);
      break;
    case PROP_TRANSFER_USE_PARTIAL:
      job->transfer_use_partial = g_value_get_enum (value);
      break;
    case PROP_TRANSFER_VERIFY_FILE:
      job->transfer_verify_file = g_value_get_enum (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}



static void
thunar_transfer_job_check_pause (ThunarTransferJob *job)
{
  _thunar_return_if_fail (THUNAR_IS_TRANSFER_JOB (job));
  while (thunar_job_is_paused (THUNAR_JOB (job)) && !thunar_job_is_cancelled (THUNAR_JOB (job)))
    {
      g_usleep (500 * 1000); /* 500ms pause */
    }
}



static void
thunar_transfer_job_progress (goffset  current_num_bytes,
                              goffset  total_num_bytes,
                              gpointer user_data)
{
  ThunarTransferJob *job = user_data;

  _thunar_return_if_fail (THUNAR_IS_TRANSFER_JOB (job));

  thunar_transfer_job_check_pause (job);

  if (G_LIKELY (job->total_size > 0))
    {
      /* update total progress */
      job->total_progress += (current_num_bytes - job->file_progress);

      /* update file progress */
      job->file_progress = current_num_bytes;

      /* the actual code checks if (file size [byte]) > (transfer rate [byte/s]) * (0.5 [s]) */
      /* which means that the file is bigger than what is transferred in 500ms on average */
      gboolean force = current_num_bytes == total_num_bytes && total_num_bytes > (goffset) (job->transfer_rate / 2);
      thunar_transfer_job_update_progress_display (job, force);
    }
}



static void
thunar_transfer_job_update_progress_display (ThunarTransferJob *job,
                                             gboolean           force)
{
  guint64 new_percentage;
  gint64  current_time;
  gint64  expired_time;
  guint64 transfer_rate;

  /* compute the new percentage after the progress we've made */
  new_percentage = (job->total_progress * 100.0) / job->total_size;

  /* get current time */
  current_time = g_get_real_time ();
  expired_time = current_time - job->last_update_time;

  /* update not more then every 500ms if `force` not set */
  if (expired_time > (500 * 1000) || force)
    {
      /* calculate the transfer rate in the last expired time */
      transfer_rate = (job->total_progress - job->last_total_progress) / ((gfloat) expired_time / G_USEC_PER_SEC);

      /* take the average of the last 10 rates (5 sec), so the output is less jumpy */
      if (job->transfer_rate > 0)
        job->transfer_rate = ((job->transfer_rate * 10) + transfer_rate) / 11;
      else
        job->transfer_rate = transfer_rate;

      /* emit the percent signal */
      thunar_job_percent (THUNAR_JOB (job), new_percentage);

      /* update internals */
      job->last_update_time = current_time;
      job->last_total_progress = job->total_progress;
    }
}



static GFileInfo *
thunar_transfer_job_query_default_info (ThunarTransferJob *job,
                                        GFile             *file,
                                        GError           **error)
{
  return g_file_query_info (file,
                            G_FILE_ATTRIBUTE_STANDARD_SIZE "," G_FILE_ATTRIBUTE_STANDARD_COPY_NAME "," G_FILE_ATTRIBUTE_STANDARD_DISPLAY_NAME "," G_FILE_ATTRIBUTE_STANDARD_TYPE,
                            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
                            thunar_job_get_cancellable (THUNAR_JOB (job)),
                            error);
}



static ThunarTransferNode *
thunar_transfer_job_create_new_node (ThunarTransferJob *job,
                                     GFile             *source_file,
                                     GFileInfo         *source_file_info,
                                     GFile             *target_file)
{
  ThunarTransferNode *new_node;

  /* allocate a new transfer node for the child */
  new_node = g_slice_new0 (ThunarTransferNode);
  new_node->source_file = g_object_ref (source_file);
  new_node->source_file_info = g_object_ref (source_file_info);
  new_node->target_file = NULL;
  new_node->child_nodes = NULL;
  new_node->ask_for_action_response = 0;
  new_node->recursive_file_count = 1;
  new_node->recursive_size = g_file_info_get_attribute_uint64 (source_file_info, G_FILE_ATTRIBUTE_STANDARD_SIZE);
  new_node->subfiles_collected = FALSE;

  /* rename the target file, in case the used fs does not support the desired name */
  if (thunar_g_file_fs_uses_fat_name_scheme (target_file))
    {
      GFile *renamed_file = thunar_g_file_transform_to_fat_name_scheme (target_file);

      if (renamed_file != NULL)
        new_node->target_file = renamed_file;
    }

  /* If no rename was done, just use the passed target_file */
  if (new_node->target_file == NULL)
    new_node->target_file = g_object_ref (target_file);

  return new_node;
}



static gboolean
thunar_transfer_job_collect_subfiles_recursively (ThunarTransferJob  *job,
                                                  ThunarTransferNode *node,
                                                  GError            **error)
{
  GError             *err = NULL;
  GList              *file_list;
  GList              *lp;

  _thunar_return_val_if_fail (THUNAR_IS_TRANSFER_JOB (job), FALSE);
  _thunar_return_val_if_fail (node != NULL && G_IS_FILE (node->source_file), FALSE);
  _thunar_return_val_if_fail (error == NULL || *error == NULL, FALSE);

  if (thunar_job_set_error_if_cancelled (THUNAR_JOB (job), error))
    return FALSE;

  /* Ignore if we already collected the subfiles for this node */
  if (node->subfiles_collected == TRUE)
    return TRUE;
  node->subfiles_collected = TRUE;

  /* update job total file count and size */
  thunar_job_set_n_total_files (THUNAR_JOB (job), thunar_job_get_n_total_files (THUNAR_JOB (job)) + 1);
  job->total_size += node->recursive_size;

  /* check if we have a directory here */
  if (g_file_info_get_file_type (node->source_file_info) == G_FILE_TYPE_DIRECTORY)
    {
      gboolean should_use_copy_name;

      /* scan the directory for immediate children */
      file_list = thunar_io_scan_directory (THUNAR_JOB (job), node->source_file,
                                            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
                                            FALSE, FALSE, FALSE, NULL, &err);

      should_use_copy_name = G_UNLIKELY (!g_file_is_native (node->source_file));

      /* add children to the transfer node */
      for (lp = file_list; err == NULL && lp != NULL; lp = lp->next)
        {
          g_autofree gchar *child_base_name = NULL;
          g_autoptr (GFileInfo) child_info = NULL;
          g_autoptr (GFile) target_file = NULL;
          ThunarTransferNode *child_node;

          thunar_transfer_job_check_pause (job);

          /* query file info */
          child_info = thunar_transfer_job_query_default_info (job, lp->data, &err);

          if (child_info == NULL)
            {
              if (g_error_matches (err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
                {
                  g_clear_error (&err);
                  break;
                }
              else
                {
                  gchar *uri = g_file_get_uri (lp->data);
                  g_warning ("Failed to query file info from file: %s. Error: %s", uri, err->message);
                  g_free (uri);
                  g_clear_error (&err);
                  continue;
                }
            }

          /* guess the target file for this node */
          if (should_use_copy_name)
            {
              child_base_name = g_strdup (g_file_info_get_attribute_string (child_info, G_FILE_ATTRIBUTE_STANDARD_COPY_NAME));
              /* copy name is NULLable, so use display name for fallback */
              if (child_base_name == NULL)
                child_base_name = g_strdup (g_file_info_get_attribute_string (child_info, G_FILE_ATTRIBUTE_STANDARD_DISPLAY_NAME));
            }
          else
            child_base_name = g_file_get_basename (lp->data);

          if (child_base_name == NULL)
            {
              /* Actually this should never happen */
              g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_IO, "Failed to read basename of source file");
              continue;
            }

          target_file = g_file_get_child (node->target_file, child_base_name);
          child_node = thunar_transfer_job_create_new_node (job, lp->data, child_info, target_file);

          /* add the child node into the list of child nodes */
          node->child_nodes = g_list_append (node->child_nodes, child_node);

          /* collect the child node */
          thunar_transfer_job_collect_subfiles_recursively (job, child_node, &err);

          /* accumulate child's total size and file count into parent */
          node->recursive_size += child_node->recursive_size;
          node->recursive_file_count += child_node->recursive_file_count;
        }

      /* release the child files */
      thunar_g_list_free_full (file_list);
    }

  if (G_UNLIKELY (err != NULL))
    {
      g_propagate_error (error, err);
      return FALSE;
    }

  return TRUE;
}



static gboolean
ttj_copy_file (ThunarTransferJob  *job,
               ThunarJobOperation *operation,
               GFile              *source_file,
               GFile              *target_file,
               GFileCopyFlags      copy_flags,
               GError            **error)
{
  GFileInfo *info;
  GFileType  source_type;
  GFileType  target_type;
  gboolean   target_exists;
  gboolean   use_partial;
  gboolean   verify_file;
  gboolean   add_to_operation = TRUE;
  gboolean   success;
  GError    *err = NULL;

  _thunar_return_val_if_fail (THUNAR_IS_TRANSFER_JOB (job), FALSE);
  _thunar_return_val_if_fail (G_IS_FILE (source_file), FALSE);
  _thunar_return_val_if_fail (G_IS_FILE (target_file), FALSE);
  _thunar_return_val_if_fail (error == NULL || *error == NULL, FALSE);

  /* reset the file progress */
  job->file_progress = 0;

  if (thunar_job_set_error_if_cancelled (THUNAR_JOB (job), error))
    return FALSE;
  thunar_transfer_job_check_pause (job);

  source_type = g_file_query_file_type (source_file, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
                                        thunar_job_get_cancellable (THUNAR_JOB (job)));

  if (thunar_job_set_error_if_cancelled (THUNAR_JOB (job), error))
    return FALSE;
  thunar_transfer_job_check_pause (job);

  target_type = g_file_query_file_type (target_file, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
                                        thunar_job_get_cancellable (THUNAR_JOB (job)));

  if (thunar_job_set_error_if_cancelled (THUNAR_JOB (job), error))
    return FALSE;
  thunar_transfer_job_check_pause (job);

  /* check if the target is a symlink and we are in overwrite mode */
  if (target_type == G_FILE_TYPE_SYMBOLIC_LINK && (copy_flags & G_FILE_COPY_OVERWRITE) != 0)
    {
      /* try to delete the symlink */
      if (!g_file_delete (target_file, thunar_job_get_cancellable (THUNAR_JOB (job)), &err))
        {
          g_propagate_error (error, err);
          return FALSE;
        }
    }

  switch (job->transfer_use_partial)
    {
    case THUNAR_USE_PARTIAL_MODE_REMOTE_ONLY:
      use_partial = !g_file_is_native (source_file) || !g_file_is_native (target_file);
      break;
    case THUNAR_USE_PARTIAL_MODE_ALWAYS:
      use_partial = TRUE;
      break;
    default:
      use_partial = FALSE;
    }

  /* try to copy the file */
  success = thunar_g_file_copy (source_file, target_file, copy_flags, use_partial,
                                thunar_job_get_cancellable (THUNAR_JOB (job)),
                                thunar_transfer_job_progress, job, &err);

  switch (job->transfer_verify_file)
    {
    case THUNAR_VERIFY_FILE_MODE_REMOTE_ONLY:
      verify_file = !g_file_is_native (source_file) || !g_file_is_native (target_file);
      break;
    case THUNAR_VERIFY_FILE_MODE_ALWAYS:
      verify_file = TRUE;
      break;
    default:
      verify_file = FALSE;
    }

  /* Only verify when the file is a regular file */
  verify_file = verify_file && (g_file_query_file_type (source_file, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, thunar_job_get_cancellable (THUNAR_JOB (job))) == G_FILE_TYPE_REGULAR);

  if (verify_file && err == NULL)
    {
      gboolean is_equal;
      thunar_job_info_message (THUNAR_JOB (job), _("Verifying file contents..."));
      is_equal = thunar_g_file_compare_contents (source_file, target_file,
                                                 thunar_job_get_cancellable (THUNAR_JOB (job)), &err);

      /* if the copied file is corrupted and yet no error*/
      if (!is_equal && err == NULL)
        {
          err = g_error_new (G_FILE_ERROR,
                             G_FILE_ERROR_AGAIN,
                             "Copied file does not match with the original");
        }
    }

  /**
   * MR !127 notes:
   * (Discussion: https://gitlab.xfce.org/xfce/thunar/-/merge_requests/127)
   *
   * Proper solution for copying lost metadata requires
   * `g_file_build_attribute_list_for_copy`, which is
   * added in Glib 2.68 (which is too recent a version
   * to add for now) so we leave a comment here. Patch
   * this when 2.68 is ready.
   **/
  if (G_UNLIKELY (err == NULL && !g_file_is_native (source_file)))
    {
      info = g_file_query_info (source_file, G_FILE_ATTRIBUTE_TIME_MODIFIED, G_FILE_QUERY_INFO_NONE,
                                thunar_job_get_cancellable (THUNAR_JOB (job)), &err);

      g_file_set_attributes_from_info (target_file, info, G_FILE_QUERY_INFO_NONE,
                                       thunar_job_get_cancellable (THUNAR_JOB (job)), &err);
      g_clear_object (&info);
    }

  /* Preserve trusted state when launchers are copied */
  if (G_UNLIKELY (err == NULL && g_file_is_native (source_file) && thunar_g_file_is_desktop_file (source_file)))
    {
      if (xfce_g_file_is_trusted (source_file, NULL, NULL) || thunar_g_file_is_in_xdg_data_dir (source_file))
        {
          xfce_g_file_set_trusted (target_file, TRUE, NULL, NULL);

          /* launchers located in the XDG_DATA_DIR often dont have a +x flag */
          thunar_g_file_set_executable_flags (target_file, NULL);
        }
    }

  /* check if there were errors */
  if (G_UNLIKELY (err != NULL && err->domain == G_IO_ERROR))
    {
      if (err->code == G_IO_ERROR_WOULD_MERGE
          || (err->code == G_IO_ERROR_EXISTS
              && source_type == G_FILE_TYPE_DIRECTORY
              && target_type == G_FILE_TYPE_DIRECTORY))
        {
          /* we tried to overwrite a directory with a directory. Propagate the error, so that the user can decide what to do */

          /* in case of a merge, do not register the directory, its descendants
           * will be registered because of the recursion either way */
          add_to_operation = FALSE;
        }
      else if (err->code == G_IO_ERROR_WOULD_RECURSE)
        {
          g_clear_error (&err);

          /* we tried to copy a directory and either
           *
           * - the target did not exist which means we simple have to
           *   create the target directory
           *
           * or
           *
           * - the target is not a directory and we tried to overwrite it in
           *   which case we have to delete it first and then create the target
           *   directory
           */

          /* check if the target file exists */
          target_exists = g_file_query_exists (target_file,
                                               thunar_job_get_cancellable (THUNAR_JOB (job)));

          /* abort on cancellation, continue otherwise */
          if (!thunar_job_set_error_if_cancelled (THUNAR_JOB (job), &err))
            {
              if (target_exists)
                {
                  /* the target still exists and thus is not a directory. try to remove it */
                  add_to_operation = TRUE;
                  g_file_delete (target_file,
                                 thunar_job_get_cancellable (THUNAR_JOB (job)),
                                 &err);
                }

              /* abort on error or cancellation, continue otherwise */
              if (err == NULL)
                {
                  /* now try to create the directory */
                  g_file_make_directory (target_file,
                                         thunar_job_get_cancellable (THUNAR_JOB (job)),
                                         &err);
                }
            }
        }
      else if (success && err->code == G_IO_ERROR_NOT_SUPPORTED)
        {
          /* It might happen that some copy flags are not supported by the target filesystem, but the operation actually worked */
          /* In such a case, just ignore the error */
          g_clear_error (&err);
        }
    }

  if (G_UNLIKELY (err != NULL))
    {
      g_propagate_error (error, err);
      return FALSE;
    }
  else
    {
      if (operation != NULL && add_to_operation)
        {
          if (copy_flags & G_FILE_COPY_OVERWRITE)
            thunar_job_operation_overwrite (operation, target_file);

          thunar_job_operation_add (operation, source_file, target_file);
        }
      return TRUE;
    }
}



static void
thunar_transfer_job_skip_node (ThunarTransferJob  *job,
                               ThunarTransferNode *node)
{
  job->total_size -= node->recursive_size;
  thunar_job_set_n_total_files (THUNAR_JOB (job),
                                thunar_job_get_n_total_files (THUNAR_JOB (job)) - node->recursive_file_count);
  thunar_transfer_job_update_progress_display (job, FALSE);
}



/**
 * thunar_transfer_job_copy_file:
 * @job                : a #ThunarTransferJob.
 * @node               : The node containing all relevant copy information
 * @error              : return location for errors or %NULL.
 *
 * Tries to copy node->source_file to node->target_file. The real destination is the
 * return value and may differ from node->target_file (e.g. if you try to copy
 * the file "/foo/bar" into the same directory you'll end up with something
 * like "/foo/copy of bar" instead of "/foo/bar"). If an existing file would
 * be replaced, the user is asked to confirm replace or rename it (the response will be stored in the TransferNode)
 *
 **/
static void
thunar_transfer_job_copy_file (ThunarTransferJob  *job,
                               ThunarJobOperation *operation,
                               ThunarTransferNode *node,
                               GError            **error)
{
  GFile            *dest_file = node->target_file;
  GFileCopyFlags    copy_flags = G_FILE_COPY_NOFOLLOW_SYMLINKS;
  GError           *err = NULL;
  gint              n_rename = 0;

  _thunar_return_if_fail (THUNAR_IS_TRANSFER_JOB (job));
  _thunar_return_if_fail (error == NULL || *error == NULL);

  /* abort on cancellation */
  if (thunar_job_set_error_if_cancelled (THUNAR_JOB (job), error))
    return;

  /* various attempts to copy the file */
  while (err == NULL)
    {
      GFile *target;

      thunar_transfer_job_check_pause (job);

      if (G_LIKELY (!g_file_equal (node->source_file, dest_file)))
        {
          target = g_object_ref (dest_file);
        }
      else
        {
          target = thunar_io_jobs_util_next_duplicate_file (THUNAR_JOB (job), node->source_file, THUNAR_NEXT_FILE_NAME_MODE_COPY, &err);
          node->ask_for_action_response = THUNAR_JOB_RESPONSE_RENAME;
        }

      if (err == NULL)
        {
          /* try to copy the file from source file to the duplicate file */
          if (ttj_copy_file (job, operation, node->source_file, target, copy_flags, &err))
            {
              /* update the target file */
              g_object_unref (node->target_file);
              node->target_file = target;
              return;
            }
          else /* go to error case */
            g_object_unref (target);
        }

      /* check if we can recover from this error */
      if (err->domain == G_IO_ERROR && err->code == G_IO_ERROR_EXISTS)
        {
          /* reset the error */
          g_clear_error (&err);

          /* if necessary, ask the user whether to replace / rename / merge */
          if (node->ask_for_action_response == 0)
            node->ask_for_action_response = thunar_job_ask_for_action (THUNAR_JOB (job), node->source_file, dest_file, &err);

          if (err != NULL)
            break;

          /* add overwrite flag and retry if we should overwrite */
          if (node->ask_for_action_response == THUNAR_JOB_RESPONSE_REPLACE)
            {
              copy_flags |= G_FILE_COPY_OVERWRITE;
              continue;
            }
          else if (node->ask_for_action_response == THUNAR_JOB_RESPONSE_MERGE)
            {
              /* Skip that file (already exists) */
              return;
            }
          else if (node->ask_for_action_response == THUNAR_JOB_RESPONSE_RENAME)
            {
              GFile *renamed_file;
              renamed_file = thunar_io_jobs_util_next_renamed_file (THUNAR_JOB (job),
                                                                    node->source_file,
                                                                    dest_file,
                                                                    ++n_rename, &err);
              if (renamed_file != NULL)
                {
                  if (err != NULL)
                    g_object_unref (renamed_file);
                  else
                    {
                      dest_file = renamed_file;
                    }
                }
            }

          /* tell the caller we skipped the file if the user doesn't want to retry/overwrite */
          else if (node->ask_for_action_response == THUNAR_JOB_RESPONSE_SKIP)
            {
              thunar_transfer_job_skip_node (job, node);
              return;
            }
        }
    }

  _thunar_assert (err != NULL);

  g_propagate_error (error, err);
  return;
}



static void
thunar_transfer_node_reparent_target_recursive (ThunarTransferNode *node,
                                                GFile              *new_target_parent)
{
  g_autofree gchar *target_basename;

  /* Cannot use COPYNAME or DISPLAYNAME for a file which might not exist yet */
  target_basename = g_file_get_basename (node->target_file);

  g_object_unref (node->target_file);
  node->target_file = g_file_get_child (new_target_parent, target_basename);

  for (GList *lp = node->child_nodes; lp != NULL; lp = lp->next)
    thunar_transfer_node_reparent_target_recursive (lp->data, node->target_file);
}



static void
thunar_transfer_job_remove_node (ThunarTransferJob  *job,
                                 ThunarTransferNode *node)
{
  g_autoptr (ThunarThumbnailCache) thumbnail_cache = NULL;
  g_autoptr (ThunarApplication) application = NULL;
  GError           *err = NULL;

  _thunar_return_if_fail (THUNAR_IS_TRANSFER_JOB (job));
  _thunar_return_if_fail (node != NULL && G_IS_FILE (node->source_file));

  application = thunar_application_get ();
  thumbnail_cache = thunar_application_get_thumbnail_cache (application);

  while (TRUE)
    {
      thunar_transfer_job_check_pause (job);

      if (g_file_delete (node->source_file,
                         thunar_job_get_cancellable (THUNAR_JOB (job)),
                         &err))
        {
          /* notify the thumbnail cache of the delete operation */
          thunar_thumbnail_cache_delete_file (thumbnail_cache, node->source_file);
          return;
        }
      else
        {
          ThunarJobResponse skip_response;

          /* ask the user to retry */
          skip_response = thunar_job_ask_skip (THUNAR_JOB (job), _("Failed to move file \"%s\": %s"),
                                               g_file_info_get_display_name (node->source_file_info),
                                               err->message);

          /* reset the error */
          g_clear_error (&err);

          /* check whether to retry */
          if (G_UNLIKELY (skip_response == THUNAR_JOB_RESPONSE_RETRY))
            continue;

          return;
        }
    }
}



static void
thunar_transfer_job_copy_node (ThunarTransferJob  *job,
                               ThunarJobOperation *operation,
                               ThunarTransferNode *node,
                               GError            **error)
{
  g_autoptr (ThunarThumbnailCache) thumbnail_cache = NULL;
  g_autoptr (ThunarApplication) application = NULL;
  g_autoptr (GFileInfo) info = NULL;
  GError *err = NULL;
  g_autoptr (GFile) real_target_file = NULL;

  _thunar_return_if_fail (THUNAR_IS_TRANSFER_JOB (job));
  _thunar_return_if_fail (node != NULL && G_IS_FILE (node->source_file));
  _thunar_return_if_fail (error == NULL || *error == NULL);

  /* take a reference on the thumbnail cache */
  application = thunar_application_get ();
  thumbnail_cache = thunar_application_get_thumbnail_cache (application);

  /* update progress information */
  thunar_job_info_message (THUNAR_JOB (job), "%s", g_file_info_get_display_name (node->source_file_info));

retry_copy:
  thunar_transfer_job_check_pause (job);

  /* copy the item specified by this node (not recursively) */
  thunar_transfer_job_copy_file (job, operation, node, &err);
  if (err == NULL)
    {
      /* A directory was skipped, because it's files have to be merged */
      if (node->ask_for_action_response == THUNAR_JOB_RESPONSE_MERGE)
        {
          /* Let's copy the children */
          for (GList *lp = node->child_nodes; lp != NULL; lp = lp->next)
            {
              thunar_transfer_job_copy_node (job, operation, lp->data, &err);
              if (G_UNLIKELY (err != NULL))
                {
                  g_propagate_error (error, err);
                  return;
                }
            }
        }
      else if (node->ask_for_action_response != THUNAR_JOB_RESPONSE_SKIP)
        {
          /* notify the thumbnail cache of the copy operation */
          thunar_thumbnail_cache_copy_file (thumbnail_cache,
                                            node->source_file,
                                            node->target_file);

          for (GList *lp = node->child_nodes; lp != NULL; lp = lp->next)
            {
              /* Update the target file for all children recursively */
              thunar_transfer_node_reparent_target_recursive (lp->data, node->target_file);

              /* And copy them as well */
              thunar_transfer_job_copy_node (job, operation, lp->data, &err);
              if (G_UNLIKELY (err != NULL))
                {
                  g_propagate_error (error, err);
                  return;
                }
            }

          thunar_transfer_job_check_pause (job);

          /* try to remove the source directory if we are on copy+remove fallback for move */
          if (job->type == THUNAR_TRANSFER_JOB_MOVE)
            thunar_transfer_job_remove_node (job, node);
        }
    }
  else
    {
      /* we can only skip if there is space left on the device */
      if (err->domain != G_IO_ERROR || err->code != G_IO_ERROR_NO_SPACE)
        {
          ThunarJobResponse skip_response;

          /* ask the user to skip this node and all subnodes */
          skip_response = thunar_job_ask_skip (THUNAR_JOB (job), _("Failed to copy file \"%s\": %s"),
                                               g_file_info_get_display_name (node->source_file_info), err->message);

          /* reset the error */
          g_clear_error (&err);

          /* check whether to retry */
          if (G_UNLIKELY (skip_response == THUNAR_JOB_RESPONSE_RETRY))
            {
              /* reset progress for that file to prevent counting it twice */
              job->total_progress -= job->file_progress;
              job->file_progress = 0;
              goto retry_copy;
            }

          /* drop the target file, so that it will not be listed as 'new file' */
          g_clear_object (&node->target_file);

          /* adjust total size to account for the skipped node */
          thunar_transfer_job_skip_node (job, node);
        }
    }

  /* propagate error if we failed or the job was cancelled */
  if (G_UNLIKELY (err != NULL))
    g_propagate_error (error, err);
}



static gboolean
thunar_transfer_job_check_free_space (ThunarTransferJob *transfer_job,
                                      GError           **error)
{
  GFileInfo *filesystem_info;
  guint64    free_space;
  GFile     *dest;
  gboolean   succeed = TRUE;
  gchar     *size_string;

  _thunar_return_val_if_fail (THUNAR_IS_TRANSFER_JOB (transfer_job), FALSE);

  /* total size is nul, should be fine */
  if (transfer_job->total_size == 0 || transfer_job->transfer_node_list == NULL)
    return TRUE;

  /* Intra-filesystem moves do not require additional space */
  if (transfer_job->type == THUNAR_TRANSFER_JOB_MOVE)
    {
      ThunarTransferNode *first_node = transfer_job->transfer_node_list->data;

      if (transfer_job->source_device_fs_id == NULL)
        thunar_transfer_job_fill_source_device_info (transfer_job, first_node->source_file);
      if (transfer_job->target_device_fs_id == NULL)
        thunar_transfer_job_fill_target_device_info (transfer_job, first_node->target_file);

      if (transfer_job->source_device_fs_id != NULL
          && g_strcmp0 (transfer_job->source_device_fs_id, transfer_job->target_device_fs_id) == 0)
        return TRUE;
    }

  /* for all actions in thunar use the same target directory so
   * although not all files are checked, this should work nicely */
  dest = g_file_get_parent (((ThunarTransferNode *) transfer_job->transfer_node_list->data)->target_file);

  /* query information about the filesystem */
  filesystem_info = g_file_query_filesystem_info (dest, THUNARX_FILESYSTEM_INFO_NAMESPACE,
                                                  thunar_job_get_cancellable (THUNAR_JOB (transfer_job)),
                                                  NULL);

  /* unable to query the info, this could happen on some backends */
  if (filesystem_info == NULL)
    {
      g_object_unref (G_OBJECT (dest));
      return TRUE;
    }

  if (g_file_info_has_attribute (filesystem_info, G_FILE_ATTRIBUTE_FILESYSTEM_FREE))
    {
      free_space = g_file_info_get_attribute_uint64 (filesystem_info, G_FILE_ATTRIBUTE_FILESYSTEM_FREE);
      if (transfer_job->total_size > free_space)
        {
          GFileInfo *dest_info;
          gchar     *dest_name = NULL;

          /* some info about the file */
          dest_info = g_file_query_info (dest, G_FILE_ATTRIBUTE_STANDARD_DISPLAY_NAME, G_FILE_QUERY_INFO_NONE,
                                         thunar_job_get_cancellable (THUNAR_JOB (transfer_job)),
                                         NULL);
          if (dest_info != NULL)
            {
              dest_name = g_strdup (g_file_info_get_display_name (dest_info));
              g_object_unref (G_OBJECT (dest_info));
            }

          if (dest_name == NULL)
            {
              gchar *base_name = g_file_get_basename (dest);
              dest_name = g_filename_display_name (base_name);
              g_free (base_name);
            }

          size_string = g_format_size_full (transfer_job->total_size - free_space,
                                            transfer_job->file_size_binary ? G_FORMAT_SIZE_IEC_UNITS : G_FORMAT_SIZE_DEFAULT);
          succeed = thunar_job_ask_no_size (THUNAR_JOB (transfer_job),
                                            _("Error while copying to \"%s\": %s more space is "
                                               "required to copy to the destination"),
                                            dest_name, size_string);
          g_free (size_string);
          g_free (dest_name);
        }
    }

  /* We used to check G_FILE_ATTRIBUTE_ACCESS_CAN_WRITE here,
   * but it's not completely reliable, especially on remote file systems.
   * The downside is that operations on read-only files fail with a generic
   * error message.
   * More details: https://bugzilla.xfce.org/show_bug.cgi?id=15367#c16 */

  g_object_unref (filesystem_info);
  g_object_unref (G_OBJECT (dest));

  return succeed;
}


static gboolean
thunar_transfer_job_prepare_untrash_file (ThunarJob          *job,
                                          ThunarTransferNode *node,
                                          GError            **error)
{
  ThunarJobResponse response;
  GFile            *target_parent;
  gboolean          parent_exists;
  gchar            *base_name;
  gchar            *parent_display_name;

  /* update progress information */
  thunar_job_info_message (job, _("Restoring \"%s\""),
                           g_file_info_get_display_name (node->source_file_info));

  /* determine the parent file */
  target_parent = g_file_get_parent (node->target_file);
  /* check if the parent exists */
  if (target_parent != NULL)
    parent_exists = g_file_query_exists (target_parent, thunar_job_get_cancellable (job));
  else
    parent_exists = FALSE;

  /* abort on cancellation */
  if (thunar_job_set_error_if_cancelled (job, error))
    {
      if (target_parent != NULL)
        g_object_unref (target_parent);
      return FALSE;
    }

  if (target_parent != NULL && !parent_exists)
    {
      /* determine the display name of the parent */
      base_name = g_file_get_basename (target_parent);
      parent_display_name = g_filename_display_name (base_name);
      g_free (base_name);

      /* ask the user whether he wants to create the parent folder because its gone */
      response = thunar_job_ask_create (THUNAR_JOB (job),
                                        _("The folder \"%s\" does not exist anymore but is "
                                          "required to restore the file \"%s\" from the "
                                          "trash"),
                                        parent_display_name,
                                        g_file_info_get_display_name (node->source_file_info));

      /* abort if cancelled */
      if (G_UNLIKELY (response == THUNAR_JOB_RESPONSE_CANCEL))
        {
          g_free (parent_display_name);
          if (target_parent != NULL)
            g_object_unref (target_parent);
          return FALSE;
        }

      /* try to create the parent directory */
      if (!g_file_make_directory_with_parents (target_parent,
                                               thunar_job_get_cancellable (job),
                                               error))
        {
          if (!thunar_job_is_cancelled (job))
            {
              g_clear_error (error);

              /* overwrite the internal GIO error with something more user-friendly */
              g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                           _("Failed to restore the folder \"%s\""),
                           parent_display_name);
            }

          g_free (parent_display_name);
          if (target_parent != NULL)
            g_object_unref (target_parent);
          return FALSE;
        }

      /* clean up */
      g_free (parent_display_name);
    }

  if (target_parent != NULL)
    g_object_unref (target_parent);
  return TRUE;
}


static gboolean
thunar_transfer_job_move_file_with_rename (ThunarJob          *job,
                                           ThunarJobOperation *operation,
                                           ThunarTransferNode *node,
                                           GFileCopyFlags      flags,
                                           GError            **error)
{
  gboolean move_rename_successful = FALSE;
  gint     n_rename = 1;
  GFile   *renamed_file;

  while (TRUE)
    {
      g_clear_error (error);
      renamed_file = thunar_io_jobs_util_next_renamed_file (THUNAR_JOB (job),
                                                            node->source_file,
                                                            node->target_file,
                                                            n_rename++, error);
      if (renamed_file == NULL)
        return FALSE;

      /* Try to move it again to the new renamed file.
       * Directly try to move, because it is racy to first check for file existence
       * and then execute something based on the outcome of that. */
      move_rename_successful = g_file_move (node->source_file,
                                            renamed_file,
                                            flags,
                                            thunar_job_get_cancellable (job),
                                            NULL, NULL, error);
      if (!move_rename_successful && !thunar_job_is_cancelled (job) && ((*error)->code == G_IO_ERROR_EXISTS))
        {
          g_object_unref (renamed_file);
          continue;
        }

      /* Log the operation if the move and rename were successful and logging is enabled */
      if (operation != NULL)
        thunar_job_operation_add (operation, node->source_file, renamed_file);

      g_object_unref (renamed_file);
      return move_rename_successful;
    }
}


static gboolean
thunar_transfer_job_move_file (ThunarJob            *job,
                               ThunarJobOperation   *operation,
                               ThunarTransferNode   *node,
                               GFileCopyFlags        move_flags,
                               ThunarThumbnailCache *thumbnail_cache,
                               GError              **error)
{
  ThunarTransferJob *transfer_job = THUNAR_TRANSFER_JOB (job);
  gboolean           move_successful;

  /* update progress information */
  thunar_job_info_message (job, _("Moving \"%s\""), g_file_info_get_display_name (node->source_file_info));

  move_successful = g_file_move (node->source_file,
                                 node->target_file,
                                 move_flags,
                                 thunar_job_get_cancellable (job),
                                 NULL, NULL, error);
  /* if the file already exists, ask the user if they want to overwrite, rename or skip it */
  if (!move_successful && (*error)->code == G_IO_ERROR_EXISTS)
    {
      g_clear_error (error);
      if (node->ask_for_action_response == 0)
        node->ask_for_action_response = thunar_job_ask_for_action (THUNAR_JOB (job), node->source_file, node->target_file, NULL);

      /* if the user chose to overwrite then try to do so */
      if (node->ask_for_action_response == THUNAR_JOB_RESPONSE_REPLACE)
        {
          /* Note that G_FILE_COPY_OVERWRITE is not supported for directories! */
          /* This case only will be executed for single files */
          move_successful = g_file_move (node->source_file,
                                         node->target_file,
                                         move_flags | G_FILE_COPY_OVERWRITE,
                                         thunar_job_get_cancellable (job),
                                         NULL, NULL, error);

          if (operation != NULL && move_successful)
            {
              thunar_job_operation_overwrite (operation, node->target_file);
              thunar_job_operation_add (operation, node->source_file, node->target_file);
            }
        }
      /* if the user chose to rename then try to do so */
      else if (node->ask_for_action_response == THUNAR_JOB_RESPONSE_RENAME)
        {
          move_successful = thunar_transfer_job_move_file_with_rename (job, operation, node, move_flags, error);
        }
      else if (node->ask_for_action_response == THUNAR_JOB_RESPONSE_MERGE)
        {
          g_clear_error (error);

          /* Let's move all files inside the directory */
          thunar_transfer_job_collect_subfiles_recursively (THUNAR_TRANSFER_JOB (job), node, error);

          for (GList *lp = node->child_nodes; lp != NULL; lp = lp->next)
            thunar_transfer_job_move_file (job, operation, lp->data, move_flags, thumbnail_cache, error);

          /* Remove the folder itself */
          thunar_transfer_job_remove_node (THUNAR_TRANSFER_JOB (job), node);
        }
      /* if the user chose to cancel then abort all remaining file moves */
      else if (node->ask_for_action_response == THUNAR_JOB_RESPONSE_CANCEL)
        {
          /* Drop the taregt file, so it wont be shown as "new file" */
          g_clear_object (&node->target_file);
          return FALSE;
        }
      else if (node->ask_for_action_response == THUNAR_JOB_RESPONSE_SKIP)
        {
          /* adjust total size to account for the skipped node */
          thunar_transfer_job_skip_node (transfer_job, node);
        }
    }
  else
    {
      if (operation != NULL)
        thunar_job_operation_add (operation, node->source_file, node->target_file);
    }

  if (*error == NULL)
    {
      if (move_successful)
        {
          /* notify the thumbnail cache of the move operation */
          thunar_thumbnail_cache_move_file (thumbnail_cache,
                                            node->source_file,
                                            node->target_file);
        }
    }
  /* prepare for the fallback copy and delete if appropriate */
  else if (!thunar_job_is_cancelled (job) && (((*error)->code == G_IO_ERROR_NOT_SUPPORTED) || ((*error)->code == G_IO_ERROR_WOULD_MERGE) || ((*error)->code == G_IO_ERROR_WOULD_RECURSE)))
    {
      g_clear_error (error);

      /* update progress information */
      thunar_job_info_message (job, _("Could not move \"%s\" directly. "
                                   "Collecting files for copying..."),
                               g_file_info_get_display_name (node->source_file_info));

      if (!thunar_transfer_job_collect_subfiles_recursively (transfer_job, node, error))
        return FALSE;

      /* removal will be done by copy operation after copy was sucessfull */
      thunar_transfer_job_copy_node (transfer_job, operation, node, error);
    }
  return TRUE;
}



static gboolean
thunar_transfer_job_device_id_in_job_list (const char *device_fs_id,
                                           GList      *jobs)
{
  ThunarTransferJob *job;

  for (GList *ljobs = jobs; device_fs_id != NULL && ljobs != NULL; ljobs = ljobs->next)
    {
      if (THUNAR_IS_TRANSFER_JOB (ljobs->data))
        {
          job = THUNAR_TRANSFER_JOB (ljobs->data);
          if (g_strcmp0 (device_fs_id, job->source_device_fs_id) == 0)
            return TRUE;
          if (g_strcmp0 (device_fs_id, job->target_device_fs_id) == 0)
            return TRUE;
        }
    }
  return FALSE;
}



static void
thunar_transfer_job_fill_source_device_info (ThunarTransferJob *transfer_job,
                                             GFile             *file)
{
  /* query device filesystem id (unique string)
   * The source exists and can be queried directly. */
  GFileInfo *file_info = g_file_query_info (file,
                                            G_FILE_ATTRIBUTE_ID_FILESYSTEM,
                                            G_FILE_QUERY_INFO_NONE,
                                            thunar_job_get_cancellable (THUNAR_JOB (transfer_job)),
                                            NULL);
  if (file_info != NULL)
    {
      g_set_str (&transfer_job->source_device_fs_id, g_file_info_get_attribute_string (file_info, G_FILE_ATTRIBUTE_ID_FILESYSTEM));
      g_object_unref (file_info);
    }
  transfer_job->is_source_device_local = thunar_g_file_is_on_local_device (file);
}


static void
thunar_transfer_job_fill_target_device_info (ThunarTransferJob *transfer_job,
                                             GFile             *file)
{
  /*
   * To query the device id it should be done on an existing file/directory.
   * Usually the target file does not exist yet and so the parent directory
   * will be queried, and so on until reaching root directory if necessary.
   * Normally it will end in the worst case to the mounted filesystem root,
   * because that always exists. */
  GFile     *target_file = g_object_ref (file); /* start with target file */
  GFile     *target_parent;
  GFileInfo *file_info;
  while (target_file != NULL)
    {
      /* query device id */
      file_info = g_file_query_info (target_file,
                                     G_FILE_ATTRIBUTE_ID_FILESYSTEM,
                                     G_FILE_QUERY_INFO_NONE,
                                     thunar_job_get_cancellable (THUNAR_JOB (transfer_job)),
                                     NULL);
      if (file_info != NULL)
        {
          g_set_str (&transfer_job->target_device_fs_id, g_file_info_get_attribute_string (file_info, G_FILE_ATTRIBUTE_ID_FILESYSTEM));
          g_object_unref (file_info);
          break;
        }
      else /* target file or parent directory does not exist (yet) */
        {
          /* query the parent directory */
          target_parent = g_file_get_parent (target_file);
          g_object_unref (target_file);
          target_file = target_parent;
        }
    }
  g_object_unref (target_file);
  transfer_job->is_target_device_local = thunar_g_file_is_on_local_device (file);
}



static void
thunar_transfer_job_determine_copy_behavior (ThunarTransferJob *transfer_job,
                                             gboolean          *freeze_if_src_busy_p,
                                             gboolean          *freeze_if_tgt_busy_p,
                                             gboolean          *always_parallel_copy_p,
                                             gboolean          *should_freeze_on_any_other_job_p)
{
  *freeze_if_src_busy_p = FALSE;
  *freeze_if_tgt_busy_p = FALSE;
  *should_freeze_on_any_other_job_p = FALSE;
  if (transfer_job->parallel_copy_mode == THUNAR_PARALLEL_COPY_MODE_ALWAYS)
    /* never freeze, always parallel copies */
    *always_parallel_copy_p = TRUE;
  else if (transfer_job->parallel_copy_mode == THUNAR_PARALLEL_COPY_MODE_ONLY_LOCAL)
    {
      /* always parallel copy if:
       * - source device is local
       * AND
       * - target device is local
       */
      *always_parallel_copy_p = transfer_job->is_source_device_local && transfer_job->is_target_device_local;
      *freeze_if_src_busy_p = !transfer_job->is_source_device_local;
      *freeze_if_tgt_busy_p = !transfer_job->is_target_device_local;
    }
  else if (transfer_job->parallel_copy_mode == THUNAR_PARALLEL_COPY_MODE_ONLY_LOCAL_SAME_DEVICES)
    {
      /* always parallel copy if:
       * - source and target device fs are identical
       * AND
       * - source device is local
       * AND
       * - target device is local
       */
      /* freeze copy if
       * - src device fs ≠ tgt device fs and src or tgt appears in another job
       * OR
       * - src device is not local and src device appears in another job
       * OR
       * - tgt device is not local and tgt device appears in another job
       */
      if (g_strcmp0 (transfer_job->source_device_fs_id, transfer_job->target_device_fs_id) != 0)
        {
          *always_parallel_copy_p = FALSE;
          /* freeze when either src or tgt device appears on another job */
          *freeze_if_src_busy_p = TRUE;
          *freeze_if_tgt_busy_p = TRUE;
        }
      else /* same as THUNAR_PARALLEL_COPY_MODE_ONLY_LOCAL */
        {
          *always_parallel_copy_p = transfer_job->is_source_device_local && transfer_job->is_target_device_local;
          *freeze_if_src_busy_p = !transfer_job->is_source_device_local;
          *freeze_if_tgt_busy_p = !transfer_job->is_target_device_local;
        }
    }
  else if (transfer_job->parallel_copy_mode == THUNAR_PARALLEL_COPY_MODE_ONLY_LOCAL_IDLE_DEVICE)
    {
      /* always parallel copy if:
       * - source and target device fs are local
       */
      *always_parallel_copy_p = transfer_job->is_source_device_local && transfer_job->is_target_device_local;

      /* freeze copy if
       * - src / tgt device appears in another job
       */
      *freeze_if_src_busy_p = TRUE;
      *freeze_if_tgt_busy_p = TRUE;
    }
  else /* THUNAR_PARALLEL_COPY_MODE_NEVER */
    {
      /* freeze copy if another transfer job is running */
      *always_parallel_copy_p = FALSE;
      *should_freeze_on_any_other_job_p = TRUE;
    }
}



/**
 * thunar_transfer_job_can_start:
 *
 *
 **/
gboolean
thunar_transfer_job_can_start (ThunarTransferJob *transfer_job,
                               GList             *running_job_list)
{
  gboolean freeze_if_src_busy;
  gboolean freeze_if_tgt_busy;
  gboolean always_parallel_copy;
  gboolean should_freeze_on_any_other_job;

  _thunar_return_val_if_fail (THUNAR_IS_TRANSFER_JOB (transfer_job), FALSE);
  _thunar_return_val_if_fail (!thunar_job_is_cancelled (THUNAR_JOB (transfer_job)), TRUE);

  if (transfer_job->transfer_node_list == NULL)
    return TRUE;

  /* first source file */
  if (transfer_job->source_device_fs_id == NULL)
    thunar_transfer_job_fill_source_device_info (transfer_job, ((ThunarTransferNode *) transfer_job->transfer_node_list->data)->source_file);

  /* first target file */
  if (transfer_job->target_device_fs_id == NULL)
    thunar_transfer_job_fill_target_device_info (transfer_job, ((ThunarTransferNode *) transfer_job->transfer_node_list->data)->target_file);

  thunar_transfer_job_determine_copy_behavior (transfer_job,
                                               &freeze_if_src_busy,
                                               &freeze_if_tgt_busy,
                                               &always_parallel_copy,
                                               &should_freeze_on_any_other_job);

  if (should_freeze_on_any_other_job && running_job_list != NULL)
    return FALSE;
  if (freeze_if_src_busy && thunar_transfer_job_device_id_in_job_list (transfer_job->source_device_fs_id, running_job_list))
    return FALSE;
  if (freeze_if_tgt_busy && thunar_transfer_job_device_id_in_job_list (transfer_job->target_device_fs_id, running_job_list))
    return FALSE;

  return TRUE;
}



static GList *
thunar_transfer_node_append_target_files_recursive (ThunarTransferNode *node,
                                                    GList              *new_files)
{
  if (node->target_file != NULL)
    new_files = g_list_append (new_files, g_object_ref (node->target_file));

  for (GList *lp = node->child_nodes; lp != NULL; lp = lp->next)
    thunar_transfer_node_append_target_files_recursive (lp->data, new_files);

  return new_files;
}



static gboolean
thunar_transfer_job_execute (ThunarJob *job,
                             GError   **error)
{
  ThunarThumbnailCache *thumbnail_cache;
  ThunarTransferNode   *node;
  ThunarApplication    *application;
  ThunarTransferJob    *transfer_job = THUNAR_TRANSFER_JOB (job);
  ThunarJobOperation   *operation = NULL;
  GError               *err = NULL;
  GList                *lp, *lp_next;
  g_autolist (GFile) new_files_list = NULL;

  _thunar_return_val_if_fail (THUNAR_IS_TRANSFER_JOB (job), FALSE);
  _thunar_return_val_if_fail (error == NULL || *error == NULL, FALSE);

  if (thunar_job_set_error_if_cancelled (job, error))
    return FALSE;

  /* transfer starts now */
  transfer_job->start_time = g_get_real_time ();

  thunar_job_info_message (job, _("Collecting files..."));

  /* Collect all subfiles and calculate the true total_size upfront */
  for (lp = transfer_job->transfer_node_list; lp != NULL; lp = lp->next)
    {
      node = lp->data;
      if (!thunar_transfer_job_collect_subfiles_recursively (transfer_job, node, &err))
        {
          g_propagate_error (error, err);
          return FALSE;
        }
    }

  /* Now total_size is accurate for the free space check! */
  if (!thunar_transfer_job_check_free_space (transfer_job, &err))
    {
      if (err != NULL)
        {
          g_propagate_error (error, err);
          return FALSE;
        }
    }

  /* take a reference on the thumbnail cache */
  application = thunar_application_get ();
  thumbnail_cache = thunar_application_get_thumbnail_cache (application);
  g_object_unref (application);

  /* whether or not we want to log operations to the undo list */
  if (thunar_job_get_log_mode (THUNAR_JOB (transfer_job)) == THUNAR_OPERATION_LOG_OPERATIONS)
    {
      if (transfer_job->type == THUNAR_TRANSFER_JOB_MOVE)
        operation = thunar_job_operation_new (THUNAR_JOB_OPERATION_KIND_MOVE);
      else if (transfer_job->type == THUNAR_TRANSFER_JOB_COPY)
        operation = thunar_job_operation_new (THUNAR_JOB_OPERATION_KIND_COPY);
      else
        operation = NULL;
    }

  for (lp = transfer_job->transfer_node_list;
       lp != NULL && err == NULL;
       lp = lp_next)
    {
      thunar_transfer_job_check_pause (transfer_job);

      /* determine the next list items */
      lp_next = lp->next;

      /* determine the current source transfer node */
      node = lp->data;

      /* check if we are moving a file out of the trash */
      if (transfer_job->type == THUNAR_TRANSFER_JOB_MOVE
          && thunar_g_file_is_trashed (node->source_file))
        {
          if (!thunar_transfer_job_prepare_untrash_file (job, node, &err))
            break;
          if (!thunar_transfer_job_move_file (job, operation, node,
                                              G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA,
                                              thumbnail_cache, &err))
            break;
        }
      else if (transfer_job->type == THUNAR_TRANSFER_JOB_MOVE)
        {
          if (!thunar_transfer_job_move_file (job, operation, node,
                                              G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_NO_FALLBACK_FOR_MOVE | G_FILE_COPY_ALL_METADATA,
                                              thumbnail_cache, &err))
            break;
        }
      else if (transfer_job->type == THUNAR_TRANSFER_JOB_COPY)
        {
          thunar_transfer_job_copy_node (transfer_job, operation, node, &err);
        }

      /* append new files for that node */
      new_files_list = thunar_transfer_node_append_target_files_recursive (node, new_files_list);
    }

  /* release the thumbnail cache */
  g_object_unref (thumbnail_cache);

  /* check if we failed */
  if (G_UNLIKELY (err != NULL))
    {
      g_propagate_error (error, err);
      if (operation != NULL)
        g_object_unref (operation);
      return FALSE;
    }
  else
    {
#ifdef HAVE_LIBCANBERRA
      if (new_files_list == NULL)              /* no files have actually been copied or moved */
        thunar_job_set_sound_name (job, NULL); /* do not play completion sound */
#endif

      /* emit the "new-files" signal */
      thunar_job_new_files (THUNAR_JOB (job), new_files_list);

      /* Note that we only created a new thunar job operation of the appropriate kind (move or copy)
       * in a mutually exclusive way, so we know that only one operation was created. */
      if (operation != NULL)
        {
          thunar_job_operation_history_commit (operation);
          g_object_unref (operation);
        }

      return TRUE;
    }
}



static void
thunar_transfer_node_free (gpointer data)
{
  ThunarTransferNode *node = data;

  /* free all child nodes of this node */
  if (node->child_nodes != NULL)
    g_list_free_full (node->child_nodes, thunar_transfer_node_free);

  /* drop source and target file of this node */
  if (node->source_file != NULL)
    g_object_unref (node->source_file);

  if (node->target_file != NULL)
    g_object_unref (node->target_file);

  if (node->source_file_info != NULL)
    g_object_unref (node->source_file_info);

  /* release the resources of this node */
  g_slice_free (ThunarTransferNode, node);
}



ThunarJob *
thunar_transfer_job_new (GList                *source_node_list,
                         GList                *target_file_list,
                         ThunarTransferJobType type)
{
  ThunarTransferNode *node;
  ThunarTransferJob  *job;
  GList              *sp;
  GList              *tp;

  _thunar_return_val_if_fail (source_node_list != NULL, NULL);
  _thunar_return_val_if_fail (target_file_list != NULL, NULL);
  _thunar_return_val_if_fail (g_list_length (source_node_list) == g_list_length (target_file_list), NULL);

  job = g_object_new (THUNAR_TYPE_TRANSFER_JOB, NULL);
  job->type = type;

  /* add a transfer node for each source path and a matching target parent path */
  for (sp = source_node_list, tp = target_file_list;
       sp != NULL;
       sp = sp->next, tp = tp->next)
    {
      /* make sure we don't transfer root directories. this should be prevented in the GUI */
      if (G_UNLIKELY (thunar_g_file_is_root (sp->data) || thunar_g_file_is_root (tp->data)))
        continue;

      /* only process non-equal pairs unless we're copying */
      if (G_LIKELY (type != THUNAR_TRANSFER_JOB_MOVE || !g_file_equal (sp->data, tp->data)))
        {
          g_autoptr (GFileInfo) source_file_info;

          /* append transfer node for this pair of files */
          source_file_info = thunar_transfer_job_query_default_info (job, sp->data, NULL);
          node = thunar_transfer_job_create_new_node (job, sp->data, source_file_info, tp->data);
          job->transfer_node_list = g_list_append (job->transfer_node_list, node);
        }
    }

  return THUNAR_JOB (job);
}



gchar *
thunar_transfer_job_get_status (ThunarTransferJob *job)
{
  gchar   *total_size_str;
  gchar   *total_progress_str;
  gchar   *transfer_rate_str;
  GString *status;
  gulong   remaining_time;

  _thunar_return_val_if_fail (THUNAR_IS_TRANSFER_JOB (job), NULL);

  status = g_string_sized_new (100);

  /* transfer status like "22.6MB of 134.1MB" */
  total_size_str = g_format_size_full (job->total_size, job->file_size_binary ? G_FORMAT_SIZE_IEC_UNITS : G_FORMAT_SIZE_DEFAULT);
  total_progress_str = g_format_size_full (job->total_progress, job->file_size_binary ? G_FORMAT_SIZE_IEC_UNITS : G_FORMAT_SIZE_DEFAULT);
  g_string_append_printf (status, _("%s of %s"), total_progress_str, total_size_str);
  g_free (total_size_str);
  g_free (total_progress_str);

  /* show time and transfer rate after 10 seconds */
  if (job->transfer_rate > 0
      && (job->last_update_time - job->start_time) > MINIMUM_TRANSFER_TIME)
    {
      /* remaining time based on the transfer speed */
      transfer_rate_str = g_format_size_full (job->transfer_rate, job->file_size_binary ? G_FORMAT_SIZE_IEC_UNITS : G_FORMAT_SIZE_DEFAULT);
      remaining_time = (job->total_size - job->total_progress) / job->transfer_rate;

      if (remaining_time > 0)
        {
          /* insert long dash */
          g_string_append (status, " \xE2\x80\x94 ");

          if (remaining_time > 60 * 60)
            {
              remaining_time = (gulong) (remaining_time / (60 * 60));
              g_string_append_printf (status, ngettext ("%lu hour remaining (%s/sec)", "%lu hours remaining (%s/sec)", remaining_time),
                                      remaining_time, transfer_rate_str);
            }
          else if (remaining_time > 60)
            {
              remaining_time = (gulong) (remaining_time / 60);
              g_string_append_printf (status, ngettext ("%lu minute remaining (%s/sec)", "%lu minutes remaining (%s/sec)", remaining_time),
                                      remaining_time, transfer_rate_str);
            }
          else
            {
              g_string_append_printf (status, ngettext ("%lu second remaining (%s/sec)", "%lu seconds remaining (%s/sec)", remaining_time),
                                      remaining_time, transfer_rate_str);
            }
        }

      g_free (transfer_rate_str);
    }

  return g_string_free_and_steal (status);
}
