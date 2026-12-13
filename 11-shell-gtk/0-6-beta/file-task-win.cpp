/*
 * ptk-file-task.cpp
 *
 * Windows implementation inspired by SpaceFM/PCManFM
 *
 * Requirements:
 *   GTK3
 *   GLib
 *   C++17
 *   std::filesystem
 *   Win32 API
 * 
 * g++ -std=c++17 -O2 -c file-task-win.cpp $(pkg-config --cflags gtk+-3.0)
 */

#include <gtk/gtk.h>
#include <glib.h>

#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <filesystem>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <vector>
#include <string>
#include <memory>
#include <chrono>
#include <algorithm>

namespace fs = std::filesystem;

///////////////////////////////////////////////////////////////////////////////
// Public enums
///////////////////////////////////////////////////////////////////////////////

enum PtkFileTaskType
{
    PTK_TASK_COPY,
    PTK_TASK_MOVE,
    PTK_TASK_DELETE,
    PTK_TASK_TRASH,
    PTK_TASK_RENAME,
    PTK_TASK_LINK
};

enum PtkOverwriteResponse
{
    PTK_OVERWRITE_CANCEL,
    PTK_OVERWRITE_SKIP,
    PTK_OVERWRITE_REPLACE,
    PTK_OVERWRITE_REPLACE_ALL
};

///////////////////////////////////////////////////////////////////////////////
// Progress information
///////////////////////////////////////////////////////////////////////////////

struct PtkProgress
{
    uint64_t bytesTotal = 0;
    uint64_t bytesDone = 0;

    uint64_t filesTotal = 0;
    uint64_t filesDone = 0;
};

///////////////////////////////////////////////////////////////////////////////
// Main task object
///////////////////////////////////////////////////////////////////////////////

struct PtkFileTask
{
    PtkFileTaskType type;

    GtkWindow* parent_window = nullptr;
    void (*complete_notify)(PtkFileTask*, gboolean, gpointer) = nullptr;
    gpointer complete_user_data = nullptr;
    
    
    std::vector<fs::path> sources;
    fs::path destination;

    // Files the user chose to Skip. A cross-volume move must not delete the
    // source of a copy that never happened, so these keep their roots alive.
    std::vector<fs::path> skipped_sources;

    ///////////////////////////////////////////////////////////
    // Worker thread
    ///////////////////////////////////////////////////////////

    std::thread worker;

    ///////////////////////////////////////////////////////////
    // Synchronization
    ///////////////////////////////////////////////////////////

    std::mutex mutex;
    std::condition_variable pauseCondition;

    enum class TaskState { Running, Pause, Queue };
    std::atomic<TaskState> taskState{TaskState::Running};
    std::atomic<bool> complete{false};
std::atomic<bool> aborted{false};
std::atomic<bool> keep_dlg{false};

    // Teardown bookkeeping: exactly one cleanup may be queued per task, and no
    // cleanup may be queued once ptk_file_task_destroy() has started freeing it.
    std::atomic<bool> cleanup_scheduled{false};
    std::atomic<bool> disposing{false};

    // Progress notifications arrive from the worker thread at file granularity.
    // They are coalesced to one pending idle handler: a copy of a large tree
    // used to park hundreds of callbacks (and their memory) in the main context.
    std::atomic<bool> update_pending{false};

    // The file label is only ever written on the main thread; the worker parks
    // the current path here instead of calling GTK from its own thread.
    std::string current_file;
    std::mutex current_file_mutex;

    // A name collision is decided on the GTK main thread. The worker parks the
    // two paths here, queues the dialog and waits on overwrite_cond until the
    // answer (or a cancellation) arrives.
    std::mutex overwrite_mutex;
    std::condition_variable overwrite_cond;
    bool overwrite_pending = false;
    bool overwrite_done = false;
    bool overwrite_all = false;          // "Replace All" for the rest of the task
    PtkOverwriteResponse overwrite_answer = PTK_OVERWRITE_SKIP;
    std::string overwrite_src;
    std::string overwrite_dst;
    GtkWidget* overwrite_dialog = nullptr;

GtkWidget* btn_pause  = nullptr;
GtkWidget* btn_stop   = nullptr;
GtkWidget* btn_close  = nullptr;
GtkWidget* task_view  = nullptr;   // set this if you have a task manager list

    
    std::atomic<bool> cancelled{false};
    std::atomic<bool> paused{false};
    std::atomic<bool> running{false};

    ///////////////////////////////////////////////////////////
    // Progress
    ///////////////////////////////////////////////////////////

    PtkProgress progress;

    ///////////////////////////////////////////////////////////
    // GTK widgets
    ///////////////////////////////////////////////////////////

    GtkWidget* dialog = nullptr;

    GtkWidget* progressBar = nullptr;

    GtkWidget* statusLabel = nullptr;

    GtkWidget* fileLabel = nullptr;

    GtkWidget* pauseButton = nullptr;

    GtkWidget* cancelButton = nullptr;

    ///////////////////////////////////////////////////////////
    // Error state
    ///////////////////////////////////////////////////////////

    std::wstring lastErrorFile;

    DWORD lastError = ERROR_SUCCESS;

    // Every failure, including those that did not stop the task (an unreadable
    // file in a delete of many). 0 means the operation completed cleanly.
    std::atomic<guint32> errorCount{0};
};

///////////////////////////////////////////////////////////////////////////////
// Forward declarations
///////////////////////////////////////////////////////////////////////////////

// Forward declarations for GTK signal handlers
static void on_progress_dlg_response(GtkDialog* dlg, gint response, PtkFileTask* task);
static void on_progress_dlg_destroy(GtkDialog* dlg, PtkFileTask* task);
static gboolean on_progress_dlg_delete_event(GtkWidget* widget, GdkEvent* event, PtkFileTask* task);
static void set_button_states(PtkFileTask* task);

static void worker_main(PtkFileTask* task);

static gboolean ui_update(gpointer data);

static void schedule_task_cleanup(PtkFileTask* task);

static void queue_ui_update(PtkFileTask* task);

static void set_current_file(PtkFileTask* task, const std::string& path);

static void create_progress_dialog(PtkFileTask* task);

static void destroy_progress_dialog(PtkFileTask* task);

static PtkOverwriteResponse ask_overwrite(
    PtkFileTask* task,
    const fs::path& src,
    const fs::path& dst);

///////////////////////////////////////////////////////////////////////////////
// UI callbacks
///////////////////////////////////////////////////////////////////////////////

///////////////////////////////////////////////////////////////////////////////
// Main-thread marshalling
///////////////////////////////////////////////////////////////////////////////

// At most one progress update may be queued. ui_update() reads the newest
// counters when it finally runs, so dropping intermediate wake-ups loses no
// information, and a fast copy no longer allocates one idle source per chunk.
static void queue_ui_update(PtkFileTask* task)
{
    if (!task || task->disposing || task->update_pending.exchange(true))
        return;

    if (g_idle_add(ui_update, task) == 0)
        task->update_pending = false;
}

// Worker threads must never touch GTK. The name is copied here and applied by
// ui_update() on the main thread.
static void set_current_file(PtkFileTask* task, const std::string& path)
{
    {
        std::lock_guard<std::mutex> lock(task->current_file_mutex);
        task->current_file = path;
    }

    queue_ui_update(task);
}

///////////////////////////////////////////////////////////////////////////////
// Progress dialog
///////////////////////////////////////////////////////////////////////////////

static void create_progress_dialog(PtkFileTask* task)
{
    task->dialog = gtk_dialog_new();
    if (task->parent_window)
        gtk_window_set_transient_for(GTK_WINDOW(task->dialog),
                                      task->parent_window);

    gtk_window_set_title(GTK_WINDOW(task->dialog), "File Operation");
    gtk_window_set_default_size(GTK_WINDOW(task->dialog), 450, 150);

    // -----------------------------------------------------------------
    // Add buttons with response IDs (required for "response" signal)
    // -----------------------------------------------------------------
    task->btn_pause = gtk_dialog_add_button(GTK_DIALOG(task->dialog),
                                            "Pause", GTK_RESPONSE_NO);
    task->btn_stop  = gtk_dialog_add_button(GTK_DIALOG(task->dialog),
                                            "Stop", GTK_RESPONSE_CANCEL);
    task->btn_close = gtk_dialog_add_button(GTK_DIALOG(task->dialog),
                                            "Close", GTK_RESPONSE_OK);

    // Optional Help button
    gtk_dialog_add_button(GTK_DIALOG(task->dialog),
                          "Help", GTK_RESPONSE_HELP);

    // -----------------------------------------------------------------
    // Content area (same as before)
    // -----------------------------------------------------------------
    GtkWidget* area = gtk_dialog_get_content_area(GTK_DIALOG(task->dialog));
    GtkWidget* box  = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_add(GTK_CONTAINER(area), box);

    task->statusLabel = gtk_label_new("Preparing...");
    gtk_box_pack_start(GTK_BOX(box), task->statusLabel, FALSE, FALSE, 0);

    task->fileLabel = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(task->fileLabel), 0.0);
    gtk_box_pack_start(GTK_BOX(box), task->fileLabel, FALSE, FALSE, 0);

    task->progressBar = gtk_progress_bar_new();
    gtk_box_pack_start(GTK_BOX(box), task->progressBar, FALSE, FALSE, 0);

    // -----------------------------------------------------------------
    // Connect the three handlers exactly as in the original
    // -----------------------------------------------------------------
    g_signal_connect(task->dialog, "response",
                     G_CALLBACK(on_progress_dlg_response), task);
    g_signal_connect(task->dialog, "destroy",
                     G_CALLBACK(on_progress_dlg_destroy), task);
    g_signal_connect(task->dialog, "delete-event",
                     G_CALLBACK(on_progress_dlg_delete_event), task);

    gtk_widget_show_all(task->dialog);
    set_button_states(task);
}

static void destroy_progress_dialog(PtkFileTask* task)
{
    if (!task->dialog)
        return;

    gtk_widget_destroy(task->dialog);

    task->dialog = nullptr;
}


// ---------------------------------------------------------------------
// Helper: save dialog size (original uses xset – here we just keep the
// function so the three handlers match the original 1:1)
// ---------------------------------------------------------------------
static void save_progress_dialog_size(PtkFileTask* task)
{
    if (!task->dialog)
        return;

    // In the original this writes to xset.  Without xset you can store
    // the allocation in struct members if you want persistence.
    // GtkAllocation alloc;
    // gtk_widget_get_allocation(task->dialog, &alloc);
}

// ---------------------------------------------------------------------
// Helper: sync button labels / sensitivity
// ---------------------------------------------------------------------
static void set_button_states(PtkFileTask* task)
{
    if (!task->dialog)
        return;

    const char* label;
    gboolean sens = !task->complete;

    if (task->taskState == PtkFileTask::TaskState::Pause)
    {
        label = "Queue";
    }
    else if (task->taskState == PtkFileTask::TaskState::Queue)
    {
        label = "Resume";
    }
    else
    {
        label = "Pause";
    }

    // Original disables Pause for exec tasks that have no pid.
    // (Omitted here – not needed for file tasks.)

    if (task->btn_pause)
    {
        gtk_widget_set_sensitive(task->btn_pause, sens);
        gtk_button_set_label(GTK_BUTTON(task->btn_pause), label);
    }

    if (task->btn_stop)
    {
        gtk_widget_set_sensitive(task->btn_stop, !task->complete);
    }

    if (task->btn_close)
    {
        // Original: sensitive if complete OR if listed in task manager
        gtk_widget_set_sensitive(task->btn_close,
                                 task->complete || task->task_view != nullptr);
    }
}

// ---------------------------------------------------------------------
// Enhanced pause (replaces the trivial one-liner in the skeleton)
// ---------------------------------------------------------------------
static void ptk_file_task_pause(PtkFileTask* task, PtkFileTask::TaskState state)
{
    if (state == PtkFileTask::TaskState::Pause)
    {
        task->paused    = true;
        task->taskState = PtkFileTask::TaskState::Pause;
    }
    else if (state == PtkFileTask::TaskState::Queue)
    {
        task->taskState = PtkFileTask::TaskState::Queue;
    }
    else // Resume
    {
        task->paused    = false;
        task->taskState = PtkFileTask::TaskState::Running;
        task->pauseCondition.notify_all();
    }

    set_button_states(task);
}

///////////////////////////////////////////////////////////////////////////////
// Public API
///////////////////////////////////////////////////////////////////////////////

extern "C"
PtkFileTask*
ptk_file_task_new(PtkFileTaskType type)
{
    auto* task = new PtkFileTask;

    task->type = type;

    create_progress_dialog(task);

    return task;
}

extern "C"
void
ptk_file_task_add_source(
    PtkFileTask* task,
    const wchar_t* path)
{
    task->sources.emplace_back(path);
}

extern "C"
void
ptk_file_task_set_destination(
    PtkFileTask* task,
    const wchar_t* path)
{
    task->destination = path;
}

extern "C"
void
ptk_file_task_run(PtkFileTask* task)
{
    if (task->running)
        return;

    task->running = true;

    task->worker =
        std::thread(worker_main, task);
}

extern "C"
void
ptk_file_task_cancel(PtkFileTask* task)
{
    task->cancelled = true;

    task->pauseCondition.notify_all();
    task->overwrite_cond.notify_all();   /* release a worker waiting on a dialog */
}

extern "C"
void
ptk_file_task_pause(PtkFileTask* task)
{
    task->paused = true;
}

extern "C"
void
ptk_file_task_resume(PtkFileTask* task)
{
    task->paused = false;

    task->pauseCondition.notify_all();
}

extern "C"
void
ptk_file_task_destroy(PtkFileTask* task)
{
    task->disposing = true;
    task->cancelled = true;

    task->pauseCondition.notify_all();
    task->overwrite_cond.notify_all();

    if (task->worker.joinable())
        task->worker.join();

    destroy_progress_dialog(task);

    delete task;
}

extern "C" void
ptk_file_task_set_parent_window(PtkFileTask* task, GtkWindow* parent)
{
    if (!task) return;
    task->parent_window = parent;
    if (task->dialog && parent)
        gtk_window_set_transient_for(GTK_WINDOW(task->dialog), parent);
}

extern "C" void
ptk_file_task_set_complete_notify(PtkFileTask* task,
                                  void (*cb)(PtkFileTask*, gboolean, gpointer),
                                  gpointer user_data)
{
    if (!task) return;
    task->complete_notify = cb;
    task->complete_user_data = user_data;
}

extern "C" guint32
ptk_file_task_error_count(PtkFileTask* task)
{
    return task ? task->errorCount.load() : 0;
}

extern "C" guint32
ptk_file_task_last_error_code(PtkFileTask* task)
{
    return task ? (guint32)task->lastError : 0;
}

extern "C" const wchar_t*
ptk_file_task_last_error_file(PtkFileTask* task)
{
    return task ? task->lastErrorFile.c_str() : L"";
}


///////////////////////////////////////////////////////////////////////////////
// Enumeration
///////////////////////////////////////////////////////////////////////////////

struct PtkFileEntry
{
    fs::path source;
    fs::path relative;
    bool directory = false;

    uint64_t size = 0;
};

static bool should_cancel(PtkFileTask* task)
{
    if (task->cancelled)
        return true;

    while (task->paused && !task->cancelled)
    {
        std::unique_lock<std::mutex> lock(task->mutex);

        task->pauseCondition.wait_for(
            lock,
            std::chrono::milliseconds(100));
    }

    return task->cancelled;
}

static bool add_single_item(
    PtkFileTask* task,
    const fs::path& root,
    const fs::path& file,
    std::vector<PtkFileEntry>& list,
    bool include_root_name)
{
    if (should_cancel(task))
        return false;

    std::error_code ec;

    bool isDir =
        fs::is_directory(file, ec);

    if (ec)
        return true;

    PtkFileEntry item;

    item.source = file;
    item.directory = isDir;

    if (file == root)
    {
        item.relative = file.filename();

        /* A source path that ends in a separator has no filename; fall back
           to the name of the folder it points at. */
        if (item.relative.empty())
            item.relative = file.parent_path().filename();
    }
    else
    {
        std::error_code rel_ec;
        item.relative = fs::relative(file, root, rel_ec);

        if (rel_ec || item.relative.empty())
            item.relative = file.filename();

        /* Copying a folder into another folder must recreate that folder
           below the destination. Without the root name every child used to
           be written one level too high, straight into the destination. */
        if (include_root_name)
        {
            fs::path root_name = root.filename();
            if (root_name.empty())
                root_name = root.parent_path().filename();

            if (!root_name.empty())
                item.relative = root_name / item.relative;
        }
    }

    if (!isDir)
    {
        item.size = fs::file_size(file, ec);

        if (ec)
            item.size = 0;

        task->progress.bytesTotal += item.size;
    }

    task->progress.filesTotal++;

    list.push_back(std::move(item));

    return true;
}

static bool enumerate_directory(
    PtkFileTask* task,
    const fs::path& root,
    std::vector<PtkFileEntry>& list,
    bool include_root_name)
{
    std::error_code ec;

    if (!add_single_item(task, root, root, list, include_root_name))
        return false;

    fs::recursive_directory_iterator it(
        root,
        fs::directory_options::skip_permission_denied,
        ec);

    fs::recursive_directory_iterator end;

    while (it != end)
    {
        if (should_cancel(task))
            return false;

        const fs::directory_entry& entry = *it;

        add_single_item(
            task,
            root,
            entry.path(),
            list,
            include_root_name);

        it.increment(ec);

        if (ec)
            ec.clear();
    }

    return true;
}

static bool enumerate_sources(
    PtkFileTask* task,
    std::vector<PtkFileEntry>& list)
{
    list.clear();

    task->progress.bytesDone = 0;
    task->progress.bytesTotal = 0;

    task->progress.filesDone = 0;
    task->progress.filesTotal = 0;

    for (const auto& source : task->sources)
    {
        if (should_cancel(task))
            return false;

        std::error_code ec;

        if (!fs::exists(source, ec))
            continue;

        if (fs::is_directory(source, ec))
        {
            /* Destination is the target folder itself, so every entry keeps
               the source folder's name as its first component. */
            if (!enumerate_directory(task, source, list, true))
                return false;
        }
        else
        {
            add_single_item(
                task,
                source.parent_path(),
                source,
                list,
                false);
        }

        queue_ui_update(task);
    }

    return !task->cancelled;
}

///////////////////////////////////////////////////////////////////////////////
// Overwrite dialog
//
// Copy and move both run on a worker thread, and GTK may only be touched on
// the main one. The worker therefore parks the collision, asks for the dialog
// through an idle callback, and blocks until the main thread posts the answer.
///////////////////////////////////////////////////////////////////////////////

static gboolean
overwrite_dialog_show (gpointer data)
{
    auto* task = static_cast<PtkFileTask*>(data);
    std::string src, dst;

    {
        std::lock_guard<std::mutex> lock(task->overwrite_mutex);
        if (!task->overwrite_pending || task->overwrite_done || task->disposing)
            return FALSE;
        src = task->overwrite_src;
        dst = task->overwrite_dst;
    }

    gchar* base = g_path_get_basename(src.c_str());
    gchar* dir  = g_path_get_dirname(dst.c_str());

    GtkWidget* dlg = gtk_message_dialog_new(
        task->parent_window,
        (GtkDialogFlags)(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        GTK_MESSAGE_QUESTION,
        GTK_BUTTONS_NONE,
        "An item named \"%s\" already exists in this folder:",
        base);

    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(dlg),
        "%s\n\nDo you want to replace it?",
        dir);

    gtk_dialog_add_button(GTK_DIALOG(dlg), "_Skip",       GTK_RESPONSE_NO);
    gtk_dialog_add_button(GTK_DIALOG(dlg), "_Replace",    GTK_RESPONSE_YES);
    gtk_dialog_add_button(GTK_DIALOG(dlg), "Replace A_ll", GTK_RESPONSE_APPLY);
    gtk_dialog_add_button(GTK_DIALOG(dlg), "_Cancel",     GTK_RESPONSE_CANCEL);
    gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_YES);

    task->overwrite_dialog = dlg;
    gint response = gtk_dialog_run(GTK_DIALOG(dlg));
    task->overwrite_dialog = nullptr;
    gtk_widget_destroy(dlg);

    PtkOverwriteResponse answer = PTK_OVERWRITE_SKIP;

    switch (response)
    {
    case GTK_RESPONSE_YES:   answer = PTK_OVERWRITE_REPLACE;     break;
    case GTK_RESPONSE_APPLY: answer = PTK_OVERWRITE_REPLACE_ALL; break;
    case GTK_RESPONSE_CANCEL: answer = PTK_OVERWRITE_CANCEL;     break;
    default:                 answer = PTK_OVERWRITE_SKIP;        break;  // esc / close box
    }

    {
        std::lock_guard<std::mutex> lock(task->overwrite_mutex);
        task->overwrite_answer = answer;
        if (answer == PTK_OVERWRITE_REPLACE_ALL)
            task->overwrite_all = true;
        task->overwrite_done = true;
    }

    task->overwrite_cond.notify_all();

    g_free(base);
    g_free(dir);

    return FALSE;
}

static PtkOverwriteResponse ask_overwrite(
    PtkFileTask* task,
    const fs::path& src,
    const fs::path& dst)
{
    {
        std::lock_guard<std::mutex> lock(task->overwrite_mutex);
        if (task->overwrite_all)
            return PTK_OVERWRITE_REPLACE;
    }

    if (task->cancelled || task->disposing)
        return PTK_OVERWRITE_CANCEL;

    {
        std::lock_guard<std::mutex> lock(task->overwrite_mutex);
        task->overwrite_src = src.u8string();
        task->overwrite_dst = dst.u8string();
        task->overwrite_answer = PTK_OVERWRITE_SKIP;
        task->overwrite_done = false;
        task->overwrite_pending = true;
    }

    if (!g_idle_add(overwrite_dialog_show, task))
    {
        std::lock_guard<std::mutex> lock(task->overwrite_mutex);
        task->overwrite_pending = false;
        return PTK_OVERWRITE_CANCEL;
    }

    std::unique_lock<std::mutex> lock(task->overwrite_mutex);

    while (!task->overwrite_done && !task->cancelled && !task->disposing)
        task->overwrite_cond.wait_for(lock, std::chrono::milliseconds(100));

    PtkOverwriteResponse answer =
        task->overwrite_done ? task->overwrite_answer : PTK_OVERWRITE_CANCEL;

    task->overwrite_pending = false;
    task->overwrite_done = false;

    return answer;
}

///////////////////////////////////////////////////////////////////////////////
// Volume helpers
///////////////////////////////////////////////////////////////////////////////

/* TRUE when a skipped file lives in this source tree. */
static bool source_had_skip(PtkFileTask* task, const fs::path& root)
{
    const std::wstring root_str = root.wstring();

    for (const auto& skipped : task->skipped_sources)
    {
        const std::wstring skipped_str = skipped.wstring();

        if (skipped_str.size() < root_str.size())
            continue;

        if (_wcsnicmp(skipped_str.c_str(), root_str.c_str(), root_str.size()) != 0)
            continue;

        if (skipped_str.size() == root_str.size() ||
            skipped_str[root_str.size()] == L'\\' ||
            skipped_str[root_str.size()] == L'/')
            return true;
    }

    return false;
}

static bool is_same_volume(const fs::path& a, const fs::path& b)
{
    wchar_t volA[MAX_PATH] = {0};
    wchar_t volB[MAX_PATH] = {0};

    if (!GetVolumePathNameW(a.c_str(), volA, MAX_PATH))
    {
        fs::path parent = a.parent_path();
        if (parent.empty() ||
            !GetVolumePathNameW(parent.c_str(), volA, MAX_PATH))
        {
            return false;
        }
    }

    if (!GetVolumePathNameW(b.c_str(), volB, MAX_PATH))
    {
        fs::path parent = b.parent_path();
        if (parent.empty() ||
            !GetVolumePathNameW(parent.c_str(), volB, MAX_PATH))
        {
            return false;
        }
    }

    return _wcsicmp(volA, volB) == 0;
}


///////////////////////////////////////////////////////////////////////////////
// CopyFileExW callback + helper functions
///////////////////////////////////////////////////////////////////////////////

struct FileFileFileCopyContext
{
    PtkFileTask* task;
    uint64_t previousBytes = 0;
};

static DWORD CALLBACK copy_progress_callback(
    LARGE_INTEGER TotalFileSize,
    LARGE_INTEGER TotalBytesTransferred,
    LARGE_INTEGER,
    LARGE_INTEGER,
    DWORD,
    DWORD,
    HANDLE,
    HANDLE,
    LPVOID lpData)
{
    auto* ctx = static_cast<FileFileFileCopyContext*>(lpData);
    auto* task = ctx->task;

    if (task->cancelled)
        return PROGRESS_CANCEL;

    while (task->paused && !task->cancelled)
    {
        std::unique_lock<std::mutex> lock(task->mutex);
        task->pauseCondition.wait_for(
            lock,
            std::chrono::milliseconds(100));
    }

    if (task->cancelled)
        return PROGRESS_CANCEL;

    uint64_t transferred =
        static_cast<uint64_t>(TotalBytesTransferred.QuadPart);

    if (transferred >= ctx->previousBytes)
    {
        task->progress.bytesDone +=
            transferred - ctx->previousBytes;

        ctx->previousBytes = transferred;
    }

    queue_ui_update(task);

    return PROGRESS_CONTINUE;
}

/* Record a failure on the task without ending it. The first failure keeps its
 * message; the count tells the dialog whether one item or several failed. */
static void set_task_error(PtkFileTask* task, DWORD code,
                           const std::wstring& file = std::wstring())
{
    task->lastError = code;
    if (!file.empty())
        task->lastErrorFile = file;
    task->errorCount.fetch_add(1, std::memory_order_relaxed);
}

static bool ensure_parent_directory(PtkFileTask* task, const fs::path& file)
{
    std::error_code ec;

    fs::create_directories(
        file.parent_path(),
        ec);

    if (ec)
    {
        set_task_error(task, ec.value(), file.wstring());
        return false;
    }

    return true;
}

static bool path_exists(const fs::path& path)
{
    std::error_code ec;

    return fs::exists(path, ec);
}

static bool remove_existing(PtkFileTask* task, const fs::path& path)
{
    std::error_code ec;

    fs::remove_all(path, ec);

    if (ec)
    {
        set_task_error(task, ec.value(), path.wstring());
        return false;
    }

    return true;
}

///////////////////////////////////////////////////////////////////////////////
// Copy one file
///////////////////////////////////////////////////////////////////////////////

static bool copy_single_file(
    PtkFileTask* task,
    const fs::path& source,
    const fs::path& destination)
{
    if (should_cancel(task))
        return false;

    // GTK is only touched on the main thread; ui_update() applies the name.
    set_current_file(task, source.u8string());

    if (!ensure_parent_directory(task, destination))
        return false;

    bool overwrite = false;

    if (path_exists(destination))
    {
        switch (ask_overwrite(task, source, destination))
        {
        case PTK_OVERWRITE_CANCEL:
            task->cancelled = true;
            return false;

        case PTK_OVERWRITE_SKIP:
            task->skipped_sources.push_back(source);
            task->progress.filesDone++;
            queue_ui_update(task);
            return true;

        case PTK_OVERWRITE_REPLACE:
        case PTK_OVERWRITE_REPLACE_ALL:
            overwrite = true;
            break;
        }

        if (overwrite)
        {
            if (!remove_existing(task, destination))
                return false;
        }
    }

    FileFileFileCopyContext ctx;
    ctx.task = task;

    BOOL cancelFlag = FALSE;

    BOOL ok =
        CopyFileExW(
            source.c_str(),
            destination.c_str(),
            copy_progress_callback,
            &ctx,
            &cancelFlag,
            COPY_FILE_RESTARTABLE);

    if (!ok)
    {
        set_task_error(task, GetLastError(), source.wstring());
        return false;
    }

    task->progress.filesDone++;

    queue_ui_update(task);

    return true;
}

///////////////////////////////////////////////////////////////////////////////
// Copy directory (creates destination directory)
///////////////////////////////////////////////////////////////////////////////

static bool copy_directory(
    PtkFileTask* task,
    const fs::path& source,
    const fs::path& destination)
{
    if (should_cancel(task))
        return false;

    std::error_code ec;

    if (fs::exists(destination, ec))
    {
        if (!fs::is_directory(destination, ec))
        {
            // A file blocks the directory path.
            set_task_error(task, ERROR_ALREADY_EXISTS, destination.wstring());
            return false;
        }
        // Directory already exists – nothing to do.
    }
    else
    {
        fs::create_directories(destination, ec);
        if (ec)
        {
            set_task_error(task, ERROR_CANNOT_MAKE, destination.wstring());
            return false;
        }
    }

    // Count the directory itself as done.
    task->progress.filesDone++;
    queue_ui_update(task);

    return true;
}

///////////////////////////////////////////////////////////////////////////////
// Copy all enumerated sources
///////////////////////////////////////////////////////////////////////////////

static bool copy_sources(PtkFileTask* task)
{
    std::vector<PtkFileEntry> entries;

    if (!enumerate_sources(task, entries))
        return false;

    for (const auto& entry : entries)
    {
        if (should_cancel(task))
            return false;

        fs::path destPath = task->destination / entry.relative;

        if (entry.directory)
        {
            if (!copy_directory(task, entry.source, destPath))
                return false;
        }
        else
        {
            if (!copy_single_file(task, entry.source, destPath))
                return false;
        }
    }

    return !task->cancelled;
}

///////////////////////////////////////////////////////////////////////////////
// Copy tree helper (for cross-volume rename fallback)
///////////////////////////////////////////////////////////////////////////////

static bool copy_tree(PtkFileTask* task, const fs::path& source, const fs::path& destination)
{
    std::error_code ec;
    bool isDir = fs::is_directory(source, ec);

    if (isDir)
    {
        if (!copy_directory(task, source, destination))
            return false;

        std::vector<PtkFileEntry> entries;
        if (!enumerate_directory(task, source, entries, false))
            return false;

        for (const auto& entry : entries)
        {
            if (should_cancel(task))
                return false;

            if (entry.source == source)
                continue; // Skip root, already created

            fs::path destPath = destination / entry.relative;

            if (entry.directory)
            {
                if (!copy_directory(task, entry.source, destPath))
                    return false;
            }
            else
            {
                if (!copy_single_file(task, entry.source, destPath))
                    return false;
            }
        }
    }
    else
    {
        if (!ensure_parent_directory(task, destination))
            return false;

        if (!copy_single_file(task, source, destination))
            return false;
    }

    return !task->cancelled;
}

///////////////////////////////////////////////////////////////////////////////
// IFileOperation progress sink for Trash
///////////////////////////////////////////////////////////////////////////////

class TrashProgressSink : public IFileOperationProgressSink
{
public:
    explicit TrashProgressSink(PtkFileTask* t) : task(t), refCount(1) {}

    virtual ~TrashProgressSink() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IFileOperationProgressSink))
        {
            *ppv = static_cast<IFileOperationProgressSink*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return InterlockedIncrement(&refCount);
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG c = InterlockedDecrement(&refCount);
        if (c == 0)
            delete this;
        return c;
    }

    HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD, IShellItem* psiItem) override
    {
        if (task->cancelled)
            return E_ABORT;

        LPWSTR path = nullptr;
        HRESULT hr = psiItem->GetDisplayName(SIGDN_FILESYSPATH, &path);
        if (SUCCEEDED(hr) && path)
        {
            gchar* utf8 = g_utf16_to_utf8(reinterpret_cast<gunichar2*>(path), -1, nullptr, nullptr, nullptr);
            if (utf8)
            {
                set_current_file(task, utf8);
                g_free(utf8);
            }
            CoTaskMemFree(path);
        }

        task->progress.filesDone++;
        queue_ui_update(task);

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem* psiItem,
                                             HRESULT hrDelete,
                                             IShellItem*) override
    {
        /* PerformOperations() can succeed while one item was refused (a file
         * held open, a read-only volume). The sink is the only place that sees
         * which item and why. */
        if (FAILED(hrDelete))
        {
            std::wstring path;
            LPWSTR name = nullptr;

            if (psiItem &&
                SUCCEEDED(psiItem->GetDisplayName(SIGDN_FILESYSPATH, &name)) &&
                name)
            {
                path = name;
                CoTaskMemFree(name);
            }

            set_task_error(task, (DWORD) hrDelete, path);
        }

        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT iWorkTotal, UINT iWorkSoFar) override
    {
        if (task->cancelled)
            return E_ABORT;

        if (iWorkTotal > 0)
        {
            task->progress.bytesTotal = iWorkTotal;
            task->progress.bytesDone = iWorkSoFar;
            queue_ui_update(task);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }

private:
    PtkFileTask* task;
    ULONG refCount;
};

// ---------------------------------------------------------------------
// on_progress_dlg_response
// ---------------------------------------------------------------------

static gboolean idle_destroy_task(gpointer data)
{
    auto* task = static_cast<PtkFileTask*>(data);

    /* Claim the update slot for teardown: once this flag is set, queue_ui_update()
     * cannot park another idle handler that would outlive this callback and touch
     * the freed task. If a refresh is already queued, let it run first and try
     * again on the next idle instead of freeing underneath it. */
    bool expected = false;
    if (!task->update_pending.compare_exchange_strong(expected, true))
        return G_SOURCE_CONTINUE;

    ptk_file_task_destroy(task);
    return G_SOURCE_REMOVE;
}

// Every path that finishes a task has to tear it down exactly once. Closing the
// dialog of a completed task and then pressing Close queued two cleanups, and
// the second one deleted an already freed task. A dialog dismissed with the
// window manager queued none at all, so that task, its dialog and its path
// vectors stayed allocated until the process exited.
static void schedule_task_cleanup(PtkFileTask* task)
{
    if (!task || task->disposing)
        return;

    bool expected = false;
    if (!task->cleanup_scheduled.compare_exchange_strong(expected, true))
        return;

    g_idle_add(idle_destroy_task, task);
}

static void on_progress_dlg_response(GtkDialog* dlg, gint response,
                                     PtkFileTask* task)
{
    save_progress_dialog_size(task);

    if (response != GTK_RESPONSE_HELP && task->complete
        && !task->complete_notify)
    {
        gtk_widget_destroy(GTK_WIDGET(dlg));
        schedule_task_cleanup(task);
        return;
    }

    switch (response)
    {
    case GTK_RESPONSE_CANCEL:           // Stop button
        task->keep_dlg = false;
        task->aborted = true;
        ptk_file_task_cancel(task);

         task->dialog = nullptr;             //meaned chatgpt
        gtk_widget_destroy(GTK_WIDGET(dlg));
       
        if (task->complete)
            schedule_task_cleanup(task);
        break;

    case GTK_RESPONSE_NO:               // Pause / Queue / Resume button
        if (task->taskState == PtkFileTask::TaskState::Pause)
        {
            ptk_file_task_pause(task, PtkFileTask::TaskState::Queue);
        }
        else if (task->taskState == PtkFileTask::TaskState::Queue)
        {
            ptk_file_task_pause(task, PtkFileTask::TaskState::Running);
        }
        else
        {
            ptk_file_task_pause(task, PtkFileTask::TaskState::Pause);
        }
        break;

    case GTK_RESPONSE_HELP:
        break;

    case GTK_RESPONSE_OK:               // Close button
    case GTK_RESPONSE_NONE:
        task->keep_dlg = false;
        gtk_widget_destroy(GTK_WIDGET(dlg));
        task->dialog = nullptr;
        if (task->complete)
            schedule_task_cleanup(task);
        break;
    }
}



// ---------------------------------------------------------------------
// on_progress_dlg_delete_event
// ---------------------------------------------------------------------
static gboolean on_progress_dlg_delete_event(GtkWidget* widget,
                                             GdkEvent* event,
                                             PtkFileTask* task)
{
    save_progress_dialog_size(task);

    // Return FALSE (allow delete) only when the task is complete or
    // when it is still visible in a task manager.
    return !(task->complete || task->task_view != nullptr);
}

// ---------------------------------------------------------------------
// on_progress_dlg_destroy
// ---------------------------------------------------------------------
static void on_progress_dlg_destroy(GtkDialog* dlg, PtkFileTask* task)
{
    task->dialog = nullptr;
    // NIE ptk_file_task_destroy() hier aufrufen — das erledigen
    // on_progress_dlg_response oder ui_update via idle_destroy_task.
    // A task that is already finished still has to be released here: closing
    // its dialog with the window manager reaches neither of those paths. The
    // scheduler ignores this call while the task is being torn down.
    if (task->complete)
        schedule_task_cleanup(task);
}



///////////////////////////////////////////////////////////////////////////////
// Count items for progress total
///////////////////////////////////////////////////////////////////////////////

static uint64_t count_sources_recursive(const std::vector<fs::path>& sources)
{
    uint64_t count = 0;
    std::error_code ec;

    for (const auto& src : sources)
    {
        if (fs::is_directory(src, ec))
        {
            count++; // directory itself
            fs::recursive_directory_iterator it(
                src,
                fs::directory_options::skip_permission_denied,
                ec);

            for (; it != fs::recursive_directory_iterator(); it.increment(ec))
            {
                if (ec)
                {
                    ec.clear();
                    continue;
                }
                count++;
            }
        }
        else
        {
            count++;
        }
    }
    return count;
}

///////////////////////////////////////////////////////////////////////////////
// Trash via IFileOperation (Recycle Bin)
///////////////////////////////////////////////////////////////////////////////

static bool trash_sources(PtkFileTask* task)
{
    IFileOperation* pFileOp = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&pFileOp));
    if (FAILED(hr))
    {
        set_task_error(task, hr);
        return false;
    }

    DWORD opFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    hr = pFileOp->SetOperationFlags(opFlags);
    if (FAILED(hr))
    {
        pFileOp->Release();
        set_task_error(task, hr);
        return false;
    }

    TrashProgressSink* sink = new TrashProgressSink(task);
    DWORD cookie = 0;
    hr = pFileOp->Advise(sink, &cookie);
    // Continue even if Advise fails – we just lose fine-grained progress.
    const bool advised = SUCCEEDED(hr) && cookie != 0;

    // Pre-count so the progress bar has a meaningful total.
    task->progress.filesTotal = count_sources_recursive(task->sources);
    task->progress.filesDone = 0;
    queue_ui_update(task);

    for (const auto& src : task->sources)
    {
        if (should_cancel(task))
            break;

        IShellItem* pItem = nullptr;
        hr = SHCreateItemFromParsingName(src.c_str(), nullptr, IID_PPV_ARGS(&pItem));
        if (SUCCEEDED(hr))
        {
            pFileOp->DeleteItem(pItem, nullptr);
            pItem->Release();
        }
        else
        {
            set_task_error(task, hr, src.wstring());
        }
    }

    if (!task->cancelled)
    {
        hr = pFileOp->PerformOperations();
        if (FAILED(hr))
            set_task_error(task, hr);

        BOOL aborted = FALSE;
        pFileOp->GetAnyOperationsAborted(&aborted);
        if (aborted)
            task->cancelled = true;
    }

    // The sink was advised (and thus referenced) as long as the operation ran;
    // the old code only unadvised when PerformOperations() had succeeded.
    if (advised)
        pFileOp->Unadvise(cookie);

    sink->Release();
    pFileOp->Release();

    return !task->cancelled;
}

///////////////////////////////////////////////////////////////////////////////
// Move implementation
///////////////////////////////////////////////////////////////////////////////

static bool move_sources(PtkFileTask* task)
{
    if (task->sources.empty())
        return true;

    // Check if all sources are on the same volume as the destination
    bool sameVolume = true;
    for (const auto& source : task->sources)
    {
        if (!is_same_volume(source, task->destination))
        {
            sameVolume = false;
            break;
        }
    }

    if (sameVolume)
    {
        // Fast path: atomic rename/move
        task->progress.filesTotal = task->sources.size();
        task->progress.filesDone = 0;
        queue_ui_update(task);

        for (const auto& source : task->sources)
        {
            if (should_cancel(task))
                return false;

            fs::path destPath = task->destination / source.filename();

            set_current_file(task, source.u8string());

            if (path_exists(destPath))
            {
                switch (ask_overwrite(task, source, destPath))
                {
                case PTK_OVERWRITE_CANCEL:
                    task->cancelled = true;
                    return false;

                case PTK_OVERWRITE_SKIP:
                    task->progress.filesDone++;
                    queue_ui_update(task);
                    continue;

                case PTK_OVERWRITE_REPLACE:
                case PTK_OVERWRITE_REPLACE_ALL:
                    if (!remove_existing(task, destPath))
                        return false;
                    break;
                }
            }

            if (!MoveFileExW(source.c_str(), destPath.c_str(), MOVEFILE_REPLACE_EXISTING))
            {
                set_task_error(task, GetLastError(), source.wstring());
                return false;
            }

            task->progress.filesDone++;
            queue_ui_update(task);
        }
        return !task->cancelled;
    }
    else
    {
        // Cross-volume: copy then delete
        if (!copy_sources(task))
            return false;

        if (task->cancelled)
            return false;

        for (const auto& src : task->sources)
        {
            if (should_cancel(task))
                return false;

            /* A skipped conflict was never copied: deleting its source would
               lose the file outright. Leave that whole source in place. */
            if (source_had_skip(task, src))
                continue;

            std::error_code ec;
            fs::remove_all(src, ec);

            if (ec)
                set_task_error(task, ec.value(), src.wstring());
        }
        return !task->cancelled;
    }
}

///////////////////////////////////////////////////////////////////////////////
// Rename implementation
///////////////////////////////////////////////////////////////////////////////

static bool rename_source(PtkFileTask* task)
{
    if (task->sources.size() != 1)
        return false;

    const auto& source = task->sources[0];
    const auto& destination = task->destination;

    set_current_file(task, source.u8string());

    if (path_exists(destination))
    {
        switch (ask_overwrite(task, source, destination))
        {
        case PTK_OVERWRITE_CANCEL:
            task->cancelled = true;
            return false;

        case PTK_OVERWRITE_SKIP:
            return true;

        case PTK_OVERWRITE_REPLACE:
        case PTK_OVERWRITE_REPLACE_ALL:
            if (!remove_existing(task, destination))
                return false;
            break;
        }
    }

    if (!MoveFileExW(source.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING))
    {
        DWORD err = GetLastError();
        if (err == ERROR_NOT_SAME_DEVICE)
        {
            // Cross-volume: copy tree then delete source
            if (!copy_tree(task, source, destination))
                return false;

            std::error_code ec;
            fs::remove_all(source, ec);
            return !task->cancelled;
        }

        set_task_error(task, err, source.wstring());
        return false;
    }

    return true;
}

///////////////////////////////////////////////////////////////////////////////
// UI refresh (called on GTK main thread via g_idle_add)
///////////////////////////////////////////////////////////////////////////////


static gboolean ui_update(gpointer data)
{
    auto* task = static_cast<PtkFileTask*>(data);

    task->update_pending = false;

    if (!task->dialog)
    {
        /* Dialog wurde bereits geschlossen — keine Widgets anfassen! */
        if (!task->running && !task->complete)
        {
            task->complete = true;
            if (task->complete_notify)
            {
                task->complete_notify(task, !task->cancelled,
                                      task->complete_user_data);
                task->complete_notify = nullptr;
            }
            schedule_task_cleanup(task);
        }
        return FALSE;
    }

    /* Progress bar */
    if (task->progress.bytesTotal > 0)
    {
        gdouble fraction = static_cast<gdouble>(task->progress.bytesDone) /
                           static_cast<gdouble>(task->progress.bytesTotal);
        if (fraction > 1.0)
            fraction = 1.0;
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(task->progressBar), fraction);
    }
    else if (task->progress.filesTotal > 0)
    {
        gdouble fraction = static_cast<gdouble>(task->progress.filesDone) /
                           static_cast<gdouble>(task->progress.filesTotal);
        if (fraction > 1.0)
            fraction = 1.0;
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(task->progressBar), fraction);
    }

    /* Current file: parked by the worker, applied here */
    std::string current_file;
    {
        std::lock_guard<std::mutex> lock(task->current_file_mutex);
        current_file = task->current_file;
    }
    if (!current_file.empty())
        gtk_label_set_text(GTK_LABEL(task->fileLabel), current_file.c_str());

    /* Status label */
    gchar* status = g_strdup_printf(
        "%" G_GUINT64_FORMAT " of %" G_GUINT64_FORMAT " files",
        task->progress.filesDone,
        task->progress.filesTotal);
    gtk_label_set_text(GTK_LABEL(task->statusLabel), status);
    g_free(status);

    /* Worker fertig? */
    if (!task->running && !task->complete)
    {
        task->complete = true;

        gtk_label_set_text(GTK_LABEL(task->statusLabel),
                           task->cancelled ? "Cancelled" : "Complete");

        // Re-arms the Close button. It is insensitive while the task runs, and
        // nothing used to turn it back on once the worker finished, which left
        // the dialog of a finished operation undismissable from inside Cabinet.
        set_button_states(task);

        if (task->complete_notify)
        {
            task->complete_notify(task, !task->cancelled,
                                  task->complete_user_data);
            task->complete_notify = nullptr;
        }

        /* Dialog schon zu? → dann jetzt aufräumen */
        if (!task->dialog)
        {
            schedule_task_cleanup(task);
        }
    }

    return FALSE; /* one-shot idle handler */
}


///////////////////////////////////////////////////////////////////////////////
// Worker thread main
///////////////////////////////////////////////////////////////////////////////

static void worker_main(PtkFileTask* task)
{
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool comNeedsUninit = (comHr == S_OK);

    switch (task->type)
    {
    case PTK_TASK_COPY:
        copy_sources(task);
        break;

    case PTK_TASK_MOVE:
        move_sources(task);
        break;

    case PTK_TASK_DELETE:
    {
        for (const auto& src : task->sources)
        {
            if (should_cancel(task))
                break;

            std::error_code ec;
            fs::remove_all(src, ec);

            if (ec)
                set_task_error(task, ec.value(), src.wstring());

            task->progress.filesDone++;
            queue_ui_update(task);
        }
        break;
    }

    case PTK_TASK_TRASH:
        trash_sources(task);
        break;

    case PTK_TASK_RENAME:
        rename_source(task);
        break;

    case PTK_TASK_LINK:
        // Not implemented in this skeleton.
        break;
    }

    if (comNeedsUninit)
        CoUninitialize();

    /* A failure without a file, such as a COM object that could not even be
     * created, still has to reach the dialog. */
    if (task->lastError != ERROR_SUCCESS && task->errorCount.load() == 0)
        task->errorCount.store(1);

    task->running = false;

    // Final UI refresh on the main thread.
    queue_ui_update(task);
}
