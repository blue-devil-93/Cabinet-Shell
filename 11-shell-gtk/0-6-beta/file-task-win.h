#ifndef FILE_TASK_WIN_H
#define FILE_TASK_WIN_H

#include <gtk/gtk.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PtkFileTask PtkFileTask;

enum PtkFileTaskType {
    PTK_TASK_COPY,
    PTK_TASK_MOVE,
    PTK_TASK_DELETE,
    PTK_TASK_TRASH,
    PTK_TASK_RENAME,
    PTK_TASK_LINK
};

typedef void (*PtkFileTaskCompleteFunc)(PtkFileTask* task, gboolean success, gpointer user_data);

PtkFileTask* ptk_file_task_new(enum PtkFileTaskType type);
void ptk_file_task_add_source(PtkFileTask* task, const wchar_t* path);
void ptk_file_task_set_destination(PtkFileTask* task, const wchar_t* path);
void ptk_file_task_set_parent_window(PtkFileTask* task, GtkWindow* parent);
void ptk_file_task_set_complete_notify(PtkFileTask* task, PtkFileTaskCompleteFunc callback, gpointer user_data);
void ptk_file_task_run(PtkFileTask* task);

/* Failure details, valid inside the completion callback. error_count is 0 for
 * a clean run; otherwise last_error_code is the first Win32/HRESULT failure
 * and last_error_file the item it happened on (may be empty). */
guint32 ptk_file_task_error_count(PtkFileTask* task);
guint32 ptk_file_task_last_error_code(PtkFileTask* task);
const wchar_t* ptk_file_task_last_error_file(PtkFileTask* task);

void ptk_file_task_cancel(PtkFileTask* task);
void ptk_file_task_pause(PtkFileTask* task);
void ptk_file_task_resume(PtkFileTask* task);
void ptk_file_task_destroy(PtkFileTask* task);

#ifdef __cplusplus
}
#endif

#endif
