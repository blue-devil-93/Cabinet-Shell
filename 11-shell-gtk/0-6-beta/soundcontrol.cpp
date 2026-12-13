/*
 * soundcontrol - the Volume Control.
 *
 * The volume mixer that Windows 95 called "Volume Control" and that tools such
 * as 3RVX put in the notification area.  This build talks to the default audio
 * output device through Core Audio (IAudioEndpointVolume), the same API 3RVX
 * uses, so the slider moves the system volume instead of one application's
 * stream.  The window follows the active GTK theme like every other program.
 */
#include "gtkui.h"
#include "winutil.h"

#include <gtk/gtk.h>
#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>

/* The audio endpoint GUIDs live in mmdevapi.lib in the Windows SDK.  This
 * mingw sysroot exports the COM interfaces but not their GUID constants, so
 * they are spelled out here; the values are the documented ones. */
static const CLSID MMDEVICE_ENUMERATOR_CLSID =
    { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
static const IID MMDEVICE_ENUMERATOR_IID =
    { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
static const IID AUDIO_ENDPOINT_VOLUME_IID =
    { 0x5CDF2C82, 0x841E, 0x4546, { 0x97, 0x22, 0x0C, 0xF7, 0x40, 0x78, 0x22, 0x9A } };

static IAudioEndpointVolume *endpoint = NULL;

static GtkWidget *window = NULL;
static GtkWidget *scale = NULL;
static GtkWidget *mute_button = NULL;
static GtkWidget *percent_label = NULL;
static GtkWidget *status_label = NULL;

/* TRUE while refresh_ui() writes the widgets, so their own change signals do
 * not try to set the volume back. */
static gboolean updating = FALSE;

static gboolean
open_endpoint (void)
{
    IMMDeviceEnumerator *enumerator = NULL;
    IMMDevice *device = NULL;

    HRESULT hr = CoCreateInstance (MMDEVICE_ENUMERATOR_CLSID, NULL, CLSCTX_ALL,
                                   MMDEVICE_ENUMERATOR_IID, (void **) &enumerator);
    if (FAILED (hr) || !enumerator)
        return FALSE;

    hr = enumerator->GetDefaultAudioEndpoint (eRender, eConsole, &device);
    if (SUCCEEDED (hr) && device)
        hr = device->Activate (AUDIO_ENDPOINT_VOLUME_IID, CLSCTX_ALL, NULL,
                               (void **) &endpoint);

    if (device)
        device->Release ();
    enumerator->Release ();

    return endpoint != NULL;
}

static void
show_percent (float level, gboolean mute)
{
    if (!percent_label)
        return;

    gchar *text = g_strdup_printf ("%d%%%s", (int) (level * 100.0f + 0.5f),
                                   mute ? "  (muted)" : "");
    gtk_label_set_text (GTK_LABEL (percent_label), text);
    g_free (text);
}

/* Read the device and move the widgets to match.  Used at start-up and once a
 * second, because the volume keys on the keyboard change it outside this
 * window. */
static void
refresh_ui (void)
{
    float level = 0.0f;
    BOOL mute = FALSE;

    if (!endpoint)
        return;

    if (FAILED (endpoint->GetMasterVolumeLevelScalar (&level)))
        return;
    if (FAILED (endpoint->GetMute (&mute)))
        mute = FALSE;

    updating = TRUE;
    gtk_range_set_value (GTK_RANGE (scale), level * 100.0);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (mute_button), mute);
    updating = FALSE;

    show_percent (level, mute);
}

static gboolean
poll_volume (gpointer data)
{
    (void) data;
    refresh_ui ();
    return G_SOURCE_CONTINUE;
}

static void
on_scale_changed (GtkRange *range, gpointer user_data)
{
    (void) user_data;

    if (updating || !endpoint)
        return;

    const float level = (float) (gtk_range_get_value (range) / 100.0);
    endpoint->SetMasterVolumeLevelScalar (level, NULL);
    show_percent (level, gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (mute_button)));
}

static void
on_mute_toggled (GtkToggleButton *button, gpointer user_data)
{
    (void) user_data;

    if (updating || !endpoint)
        return;

    const BOOL mute = gtk_toggle_button_get_active (button) ? TRUE : FALSE;
    endpoint->SetMute (mute, NULL);
    show_percent ((float) (gtk_range_get_value (GTK_RANGE (scale)) / 100.0), mute);
}

static GtkWidget *
build_window (void)
{
    GtkWidget *main_window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (main_window), "Volume Control");
    gtk_window_set_default_size (GTK_WINDOW (main_window), 300, 140);
    gtk_window_set_resizable (GTK_WINDOW (main_window), FALSE);
    gtk_container_set_border_width (GTK_CONTAINER (main_window), 10);
    g_signal_connect (main_window, "destroy", G_CALLBACK (gtk_main_quit), NULL);

    GtkWidget *vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_add (GTK_CONTAINER (main_window), vbox);

    GtkWidget *title = gtk_label_new ("Volume");
    gtk_label_set_xalign (GTK_LABEL (title), 0.0f);
    gtk_box_pack_start (GTK_BOX (vbox), title, FALSE, FALSE, 0);

    scale = gtk_scale_new_with_range (GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
    gtk_scale_set_draw_value (GTK_SCALE (scale), FALSE);
    gtk_range_set_value (GTK_RANGE (scale), 50);
    gtk_box_pack_start (GTK_BOX (vbox), scale, FALSE, FALSE, 0);
    g_signal_connect (scale, "value-changed", G_CALLBACK (on_scale_changed), NULL);

    GtkWidget *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);

    mute_button = gtk_check_button_new_with_label ("Mute");
    gtk_box_pack_start (GTK_BOX (row), mute_button, FALSE, FALSE, 0);
    g_signal_connect (mute_button, "toggled", G_CALLBACK (on_mute_toggled), NULL);

    percent_label = gtk_label_new ("");
    gtk_label_set_xalign (GTK_LABEL (percent_label), 1.0f);
    gtk_box_pack_end (GTK_BOX (row), percent_label, TRUE, TRUE, 0);

    gtk_box_pack_start (GTK_BOX (vbox), row, FALSE, FALSE, 0);

    status_label = gtk_label_new ("");
    gtk_label_set_xalign (GTK_LABEL (status_label), 0.0f);
    gtk_box_pack_start (GTK_BOX (vbox), status_label, FALSE, FALSE, 0);

    return main_window;
}

int
main (int argc, char *argv[])
{
    const HRESULT com_result = CoInitializeEx (NULL, COINIT_APARTMENTTHREADED);

    gtk_init (&argc, &argv);
    gtk_load_default_css ();

    window = build_window ();

    if (!open_endpoint ())
    {
        gtk_label_set_text (GTK_LABEL (status_label),
                            "No audio output device was found.");
        gtk_widget_set_sensitive (scale, FALSE);
        gtk_widget_set_sensitive (mute_button, FALSE);
    }
    else
    {
        refresh_ui ();
        g_timeout_add_seconds (1, poll_volume, NULL);
    }

    gtk_widget_show_all (window);
    gtk_main ();

    if (endpoint)
    {
        endpoint->Release ();
        endpoint = NULL;
    }
    if (SUCCEEDED (com_result))
        CoUninitialize ();

    return 0;
}
