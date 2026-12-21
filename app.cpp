// app.cpp
// THREADFORGE desktop app: a native GTK window showing the live dashboard,
// with the pthread HTTP server running on a background thread of the SAME
// process. Build with `make app`.
//
// Threads in this process:
//   GTK main thread    : draws the window (GTK is single-threaded by design)
//   server thread      : runs server_main() -> accept loop (the producer)
//   N worker threads   : created by server_main(), serve the connections

#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <gtk/gtk.h>
#include <libgen.h>
#include <pthread.h>
#include <unistd.h>
#include <webkit2/webkit2.h>

// Provided by server.cpp when compiled with -DTHREADFORGE_EMBED.
int server_main(int argc, char** argv);
int server_is_stopping();

static const char* APP_PORT       = "8080";
static const char* APP_WORKERS    = "8";
static const int   WIN_WIDTH      = 1440;
static const int   WIN_HEIGHT     = 900;
static const int   LOAD_DELAY_MS  = 300;   // give listen() time before loading
static const int   WATCH_EVERY_MS = 250;   // how often we check the server

// Arguments handed to server_main, exactly like the command line would be.
struct ServerArgs {
    char* argv[5];
    int   result;
};
static ServerArgs g_args;
static pthread_t  g_server_tid;
static bool       g_server_done = false;  // set by server thread, read on GTK thread

// Purpose: body of the server thread; runs the normal server main().
// Input:   pointer to ServerArgs.
// Output:  nullptr; exit status stored in ServerArgs.result.
static void* server_thread(void* arg) {
    ServerArgs* a = static_cast<ServerArgs*>(arg);
    a->result = server_main(4, a->argv);
    __atomic_store_n(&g_server_done, true, __ATOMIC_SEQ_CST);
    return nullptr;
}

// Purpose: run the server's clean shutdown when the window closes.
// Input:   GTK callback args (unused).
// Output:  none; joins the server thread, then quits GTK.
static void on_window_destroy(GtkWidget*, gpointer) {
    if (!__atomic_load_n(&g_server_done, __ATOMIC_SEQ_CST)) {
        // Target the server thread directly: its accept() returns EINTR, the
        // flag is set, and it runs the exact same shutdown path as Ctrl+C.
        pthread_kill(g_server_tid, SIGINT);
    }
    pthread_join(g_server_tid, nullptr);
    gtk_main_quit();
}

// Purpose: load the dashboard once the server is listening.
// Input:   the WebKit view.
// Output:  G_SOURCE_REMOVE so the timer runs once.
static gboolean load_dashboard(gpointer view) {
    char url[64];
    snprintf(url, sizeof url, "http://127.0.0.1:%s/", APP_PORT);
    webkit_web_view_load_uri(WEBKIT_WEB_VIEW(view), url);
    return G_SOURCE_REMOVE;
}

// Purpose: close the window if the server stopped by itself (Ctrl+C in the
//          terminal, or the port was already in use).
// Input:   the main window.
// Output:  G_SOURCE_CONTINUE while running, G_SOURCE_REMOVE once closed.
static gboolean watch_server(gpointer window) {
    if (__atomic_load_n(&g_server_done, __ATOMIC_SEQ_CST) || server_is_stopping()) {
        gtk_widget_destroy(GTK_WIDGET(window));
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

// Purpose: move into the folder holding the binary so "www/" resolves even
//          when launched from the app menu.
// Input:   none.
// Output:  0 on success, -1 on failure.
static int chdir_to_exe_dir() {
    char path[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
    if (n < 0) { perror("readlink"); return -1; }
    path[n] = '\0';
    if (chdir(dirname(path)) < 0) { perror("chdir"); return -1; }
    return 0;
}

// Purpose: entry point; start server thread, open the window, run GTK.
// Input:   GTK command-line arguments.
// Output:  the server's exit status.
int main(int argc, char** argv) {
    if (chdir_to_exe_dir() < 0) return EXIT_FAILURE;
    gtk_init(&argc, &argv);

    g_args.argv[0] = const_cast<char*>("threadforge");
    g_args.argv[1] = const_cast<char*>(APP_PORT);
    g_args.argv[2] = const_cast<char*>("--workers");
    g_args.argv[3] = const_cast<char*>(APP_WORKERS);
    g_args.argv[4] = nullptr;
    if (pthread_create(&g_server_tid, nullptr, server_thread, &g_args) != 0) {
        perror("pthread_create");
        return EXIT_FAILURE;
    }
    // Block SIGINT/SIGTERM on the GTK thread so a terminal Ctrl+C is always
    // delivered to the server thread, where it interrupts accept().
    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &block, nullptr);

    GtkWidget* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window), "THREADFORGE");
    gtk_window_set_default_size(GTK_WINDOW(window), WIN_WIDTH, WIN_HEIGHT);
    gtk_window_set_icon_from_file(GTK_WINDOW(window), "www/icon.png", nullptr);
    // Dark window background so there is no white flash before the page loads.
    GdkRGBA bg = {0.02, 0.027, 0.05, 1.0};
    GtkWidget* view = webkit_web_view_new();
    webkit_web_view_set_background_color(WEBKIT_WEB_VIEW(view), &bg);
    gtk_container_add(GTK_CONTAINER(window), view);

    g_signal_connect(window, "destroy", G_CALLBACK(on_window_destroy), nullptr);
    g_timeout_add(LOAD_DELAY_MS, load_dashboard, view);
    g_timeout_add(WATCH_EVERY_MS, watch_server, window);

    gtk_widget_show_all(window);
    gtk_main();
    return g_args.result;
}
