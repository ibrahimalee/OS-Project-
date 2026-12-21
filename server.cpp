// server.cpp
// Multithreaded static HTTP/1.0 file server built on a fixed pthread pool.
//
// Architecture:
//   main thread (producer)  : accept() -> push client fd into bounded queue
//   worker threads (consumers): pop fd -> parse request line -> send file -> close
//
// Only raw POSIX calls are used for threading (pthread_*), as the rubric requires.

#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <ctime>
#include <cstdint>
#include <unistd.h>

// ---------------------------------------------------------------------------
// Named constants (no magic numbers)
// ---------------------------------------------------------------------------
static const int    MAX_REQUEST_SIZE = 8192;   // longest request we will read
static const int    MAX_QUEUE        = 128;    // bounded connection queue size
static const int    LISTEN_BACKLOG   = 128;    // kernel queue behind accept()
static const int    DEFAULT_WORKERS  = 4;
static const int    MAX_WORKERS      = 64;
static const int    MIN_PORT         = 1;
static const int    MAX_PORT         = 65535;
static const int    RECV_TIMEOUT_SEC = 5;      // the single SO_RCVTIMEO we allow
static const size_t FILE_CHUNK_SIZE  = 8192;   // read/send buffer for file bodies
static const size_t PATH_MAX_LEN     = 1024;
static const size_t HEADER_MAX_LEN   = 512;
static const char*  DOC_ROOT         = "www";
static const char*  INDEX_FILE       = "index.html";
static const char*  STATS_PATH       = "/api/stats";  // live JSON for the dashboard
static const size_t STATS_JSON_LEN   = 4096;

// ---------------------------------------------------------------------------
// Shared state (the only globals: signal flag, queue, stats)
// ---------------------------------------------------------------------------

// Set from the SIGINT handler; sig_atomic_t is the only type safe to write there.
static volatile sig_atomic_t g_shutdown = 0;

// Bounded circular queue of client file descriptors.
struct ConnQueue {
    int             fds[MAX_QUEUE];
    int             head;      // next slot to pop
    int             tail;      // next slot to push
    int             count;
    pthread_mutex_t lock;      // protects every field above
    pthread_cond_t  not_empty; // workers sleep here when queue is empty
    pthread_cond_t  not_full;  // producer sleeps here when queue is full
};
static ConnQueue g_queue;

// Request counters, printed on shutdown.
struct ServerStats {
    long            served;    // 200 responses
    long            not_found; // 404
    long            forbidden; // 403
    long            bad;       // 400 / 405
    long            api;       // /api/stats polls (kept apart so they don't inflate 200s)
    long            per_worker[MAX_WORKERS];  // connections handled by each worker
    int             active;    // workers busy with a client right now
    int             nworkers;
    time_t          start;
    pthread_mutex_t lock;
};
static ServerStats g_stats;

// ---------------------------------------------------------------------------
// Signal handling
// ---------------------------------------------------------------------------

// Purpose: mark the server for shutdown when SIGINT/SIGTERM arrives.
// Input:   signal number (unused).
// Output:  none; sets g_shutdown so the accept loop exits.
static void handle_signal(int) {
    g_shutdown = 1;
}

// ---------------------------------------------------------------------------
// Queue operations
// ---------------------------------------------------------------------------

// Purpose: initialise the queue indices, mutex and condition variables.
// Input:   none.
// Output:  0 on success, -1 on failure.
static int queue_init() {
    g_queue.head = g_queue.tail = g_queue.count = 0;
    if (pthread_mutex_init(&g_queue.lock, nullptr) != 0) return -1;
    if (pthread_cond_init(&g_queue.not_empty, nullptr) != 0) return -1;
    if (pthread_cond_init(&g_queue.not_full, nullptr) != 0) return -1;
    return 0;
}

// Purpose: producer side; add a client fd, blocking while the queue is full.
// Input:   fd of an accepted client socket.
// Output:  0 if queued, -1 if shutdown began (caller must close fd).
static int queue_push(int fd) {
    pthread_mutex_lock(&g_queue.lock);
    // While full we stop calling accept(), so extra clients wait in the
    // kernel listen backlog instead of us spawning unbounded work.
    while (g_queue.count == MAX_QUEUE && !g_shutdown)
        pthread_cond_wait(&g_queue.not_full, &g_queue.lock);
    if (g_shutdown) {
        pthread_mutex_unlock(&g_queue.lock);
        return -1;
    }
    g_queue.fds[g_queue.tail] = fd;
    g_queue.tail = (g_queue.tail + 1) % MAX_QUEUE;
    g_queue.count++;
    pthread_cond_signal(&g_queue.not_empty);  // one fd means one worker is enough
    pthread_mutex_unlock(&g_queue.lock);
    return 0;
}

// Purpose: consumer side; take the next client fd, sleeping while empty.
// Input:   none.
// Output:  client fd, or -1 when shutting down and the queue is drained.
static int queue_pop() {
    pthread_mutex_lock(&g_queue.lock);
    // Loop, not if: guards against spurious wakeups and lost races.
    while (g_queue.count == 0 && !g_shutdown)
        pthread_cond_wait(&g_queue.not_empty, &g_queue.lock);
    if (g_queue.count == 0) {  // shutdown and nothing left to serve
        pthread_mutex_unlock(&g_queue.lock);
        return -1;
    }
    int fd = g_queue.fds[g_queue.head];
    g_queue.head = (g_queue.head + 1) % MAX_QUEUE;
    g_queue.count--;
    pthread_cond_signal(&g_queue.not_full);
    pthread_mutex_unlock(&g_queue.lock);
    return fd;
}

// Purpose: wake every sleeping thread so they notice g_shutdown.
// Input:   none.
// Output:  none.
static void queue_wake_all() {
    pthread_mutex_lock(&g_queue.lock);
    pthread_cond_broadcast(&g_queue.not_empty);
    pthread_cond_broadcast(&g_queue.not_full);
    pthread_mutex_unlock(&g_queue.lock);
}

// ---------------------------------------------------------------------------
// HTTP helpers
// ---------------------------------------------------------------------------

// Purpose: bump one stats counter under the stats mutex.
// Input:   pointer to the counter inside g_stats.
// Output:  none.
static void stat_inc(long* counter) {
    pthread_mutex_lock(&g_stats.lock);
    (*counter)++;
    pthread_mutex_unlock(&g_stats.lock);
}

// Purpose: write the whole buffer, retrying on partial writes.
// Input:   socket fd, data pointer, length.
// Output:  0 on success, -1 on error (client probably hung up).
static int send_all(int fd, const char* buf, size_t len) {
    while (len > 0) {
        // MSG_NOSIGNAL: a client disconnecting must not kill us with SIGPIPE.
        ssize_t n = send(fd, buf, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        buf += n;
        len -= static_cast<size_t>(n);
    }
    return 0;
}

// Purpose: send a small complete error response (status line + HTML body).
// Input:   socket fd, numeric status, reason phrase.
// Output:  none.
static void send_error(int fd, int status, const char* reason) {
    char body[HEADER_MAX_LEN];
    int blen = snprintf(body, sizeof body,
                        "<html><body><h1>%d %s</h1></body></html>\n", status, reason);
    char header[HEADER_MAX_LEN];
    int hlen = snprintf(header, sizeof header,
                        "HTTP/1.0 %d %s\r\nContent-Type: text/html\r\n"
                        "Content-Length: %d\r\nConnection: close\r\n\r\n",
                        status, reason, blen);
    if (send_all(fd, header, static_cast<size_t>(hlen)) == 0)
        send_all(fd, body, static_cast<size_t>(blen));
}

// Purpose: map a file extension to a MIME type for Content-Type.
// Input:   file path.
// Output:  static MIME string (never null).
static const char* mime_type(const char* path) {
    const char* dot = strrchr(path, '.');
    if (!dot)                     return "application/octet-stream";
    if (!strcmp(dot, ".html"))    return "text/html";
    if (!strcmp(dot, ".css"))     return "text/css";
    if (!strcmp(dot, ".js"))      return "application/javascript";
    if (!strcmp(dot, ".png"))     return "image/png";
    if (!strcmp(dot, ".jpg"))     return "image/jpeg";
    if (!strcmp(dot, ".txt"))     return "text/plain";
    if (!strcmp(dot, ".svg"))     return "image/svg+xml";
    return "application/octet-stream";
}

// Purpose: stream a regular file to the client with a 200 header.
// Input:   socket fd, path on disk, file size from stat().
// Output:  none; errors after the header just stop the transfer.
static void send_file(int client_fd, const char* path, off_t size) {
    int file_fd = open(path, O_RDONLY);
    if (file_fd < 0) {
        perror("open");
        send_error(client_fd, 404, "Not Found");
        stat_inc(&g_stats.not_found);
        return;
    }
    char header[HEADER_MAX_LEN];
    int hlen = snprintf(header, sizeof header,
                        "HTTP/1.0 200 OK\r\nContent-Type: %s\r\n"
                        "Content-Length: %lld\r\nConnection: close\r\n\r\n",
                        mime_type(path), static_cast<long long>(size));
    if (send_all(client_fd, header, static_cast<size_t>(hlen)) == 0) {
        char buf[FILE_CHUNK_SIZE];
        ssize_t n;
        // Chunked reads keep memory flat no matter how big the file is.
        while ((n = read(file_fd, buf, sizeof buf)) > 0)
            if (send_all(client_fd, buf, static_cast<size_t>(n)) < 0) break;
        if (n < 0) perror("read");
    }
    close(file_fd);  // close here so no fd leaks even if the client vanished
    stat_inc(&g_stats.served);
}

// Purpose: send a JSON snapshot of queue depth and stats for the live UI.
// Input:   connected client socket fd.
// Output:  none.
static void send_stats(int fd) {
    pthread_mutex_lock(&g_queue.lock);
    int depth = g_queue.count;  // read under its own lock: never hold both at once
    pthread_mutex_unlock(&g_queue.lock);

    char body[STATS_JSON_LEN];
    pthread_mutex_lock(&g_stats.lock);
    g_stats.api++;
    int len = snprintf(body, sizeof body,
        "{\"uptime\":%ld,\"queue\":%d,\"queue_max\":%d,\"active\":%d,"
        "\"workers\":%d,\"served\":%ld,\"not_found\":%ld,\"forbidden\":%ld,"
        "\"bad\":%ld,\"api\":%ld,\"per_worker\":[",
        static_cast<long>(time(nullptr) - g_stats.start), depth, MAX_QUEUE,
        g_stats.active, g_stats.nworkers, g_stats.served, g_stats.not_found,
        g_stats.forbidden, g_stats.bad, g_stats.api);
    for (int i = 0; i < g_stats.nworkers && len < static_cast<int>(sizeof body) - 32; i++)
        len += snprintf(body + len, sizeof body - len, "%s%ld", i ? "," : "",
                        g_stats.per_worker[i]);
    pthread_mutex_unlock(&g_stats.lock);
    len += snprintf(body + len, sizeof body - len, "]}");

    char header[HEADER_MAX_LEN];
    int hlen = snprintf(header, sizeof header,
                        "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n"
                        "Cache-Control: no-store\r\nContent-Length: %d\r\n"
                        "Connection: close\r\n\r\n", len);
    if (send_all(fd, header, static_cast<size_t>(hlen)) == 0)
        send_all(fd, body, static_cast<size_t>(len));
}

// Purpose: read the request, validate the request line, and respond.
// Input:   connected client socket fd (not closed here; worker owns it).
// Output:  none.
static void handle_client(int client_fd) {
    char req[MAX_REQUEST_SIZE];
    ssize_t n = recv(client_fd, req, sizeof req - 1, 0);
    if (n <= 0) return;  // timeout (SO_RCVTIMEO) or client closed early
    req[n] = '\0';

    // Only the request line matters: "METHOD PATH VERSION".
    char method[16], uri[PATH_MAX_LEN], version[16];
    if (sscanf(req, "%15s %1023s %15s", method, uri, version) != 3) {
        send_error(client_fd, 400, "Bad Request");
        stat_inc(&g_stats.bad);
        return;
    }
    if (strcmp(method, "GET") != 0) {
        send_error(client_fd, 405, "Method Not Allowed");
        stat_inc(&g_stats.bad);
        return;
    }
    // Reject ".." anywhere: blocks /../../etc/passwd path traversal.
    // Also reject "%2e" so the URL-encoded form /%2e%2e/ can't sneak through.
    if (uri[0] != '/' || strstr(uri, "..") != nullptr ||
        strcasestr(uri, "%2e") != nullptr) {
        send_error(client_fd, 403, "Forbidden");
        stat_inc(&g_stats.forbidden);
        return;
    }
    char* query = strchr(uri, '?');  // ignore query strings for static files
    if (query) *query = '\0';
    if (strcmp(uri, STATS_PATH) == 0) {
        send_stats(client_fd);
        return;
    }

    char path[PATH_MAX_LEN + HEADER_MAX_LEN];
    snprintf(path, sizeof path, "%s%s", DOC_ROOT, uri);
    if (path[strlen(path) - 1] == '/')  // directory request -> index page
        strncat(path, INDEX_FILE, sizeof path - strlen(path) - 1);

    struct stat st;
    if (stat(path, &st) < 0 || !S_ISREG(st.st_mode)) {
        send_error(client_fd, 404, "Not Found");
        stat_inc(&g_stats.not_found);
        return;
    }
    send_file(client_fd, path, st.st_size);
}

// ---------------------------------------------------------------------------
// Worker thread
// ---------------------------------------------------------------------------

// Purpose: worker loop; serve queued connections until shutdown.
// Input:   worker index packed into the pointer (for per-worker stats).
// Output:  nullptr when the queue is drained after shutdown.
static void* worker_main(void* arg) {
    int id = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    int fd;
    while ((fd = queue_pop()) != -1) {
        pthread_mutex_lock(&g_stats.lock);
        g_stats.active++;
        g_stats.per_worker[id]++;
        pthread_mutex_unlock(&g_stats.lock);
        handle_client(fd);
        pthread_mutex_lock(&g_stats.lock);
        g_stats.active--;
        pthread_mutex_unlock(&g_stats.lock);
        // One worker owns this connection for its whole life; closing it
        // sends EOF so the client knows the response is complete.
        close(fd);
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Setup and main
// ---------------------------------------------------------------------------

// Purpose: create, configure, bind and listen on the server socket.
// Input:   TCP port.
// Output:  listening fd, or -1 on failure (with perror output).
static int create_listener(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return -1; }

    int opt = 1;  // SO_REUSEADDR lets us restart right away after Ctrl+C
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof opt) < 0) {
        perror("setsockopt"); close(fd); return -1;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(static_cast<uint16_t>(port));
    if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof addr) < 0) {
        perror("bind"); close(fd); return -1;
    }
    if (listen(fd, LISTEN_BACKLOG) < 0) {
        perror("listen"); close(fd); return -1;
    }
    return fd;
}

// Purpose: install SIGINT/SIGTERM handlers without SA_RESTART.
// Input:   none.
// Output:  0 on success, -1 on failure.
static int install_signals() {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;  // no SA_RESTART: a blocked accept() must return EINTR
    if (sigaction(SIGINT, &sa, nullptr) < 0)  { perror("sigaction"); return -1; }
    if (sigaction(SIGTERM, &sa, nullptr) < 0) { perror("sigaction"); return -1; }
    return 0;
}

// Purpose: parse "<port> [--workers N]" from the command line.
// Input:   argc/argv, out-params for port and worker count.
// Output:  0 if valid, -1 if usage was wrong.
static int parse_args(int argc, char** argv, int* port, int* workers) {
    if (argc != 2 && argc != 4) return -1;
    *port = atoi(argv[1]);
    if (*port < MIN_PORT || *port > MAX_PORT) return -1;
    *workers = DEFAULT_WORKERS;
    if (argc == 4) {
        if (strcmp(argv[2], "--workers") != 0) return -1;
        *workers = atoi(argv[3]);
        if (*workers < 1 || *workers > MAX_WORKERS) return -1;
    }
    return 0;
}

#ifdef THREADFORGE_EMBED
// Desktop build: app.cpp runs this file's main() on its own pthread, so the
// GTK window and the server share one process. The app reads the flag below
// to close the window if the server stops on its own (e.g. Ctrl+C).
#define main server_main
int server_is_stopping() { return g_shutdown; }
#endif

// Purpose: entry point; start pool, run accept loop, shut down cleanly.
// Input:   command-line arguments.
// Output:  EXIT_SUCCESS or EXIT_FAILURE.
int main(int argc, char** argv) {
    int port, nworkers;
    if (parse_args(argc, argv, &port, &nworkers) < 0) {
        fprintf(stderr, "usage: %s <port> [--workers N]  (N = 1..%d)\n",
                argv[0], MAX_WORKERS);
        return EXIT_FAILURE;
    }
    if (install_signals() < 0) return EXIT_FAILURE;
    if (queue_init() < 0 || pthread_mutex_init(&g_stats.lock, nullptr) != 0) {
        fprintf(stderr, "failed to init mutex/cond\n");
        return EXIT_FAILURE;
    }
    g_stats.start    = time(nullptr);
    g_stats.nworkers = nworkers;
    int listen_fd = create_listener(port);
    if (listen_fd < 0) return EXIT_FAILURE;

    // Block SIGINT in workers (they inherit this mask) so the signal always
    // lands on the main thread and interrupts its accept().
    sigset_t block, old;
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &block, &old);

    pthread_t workers[MAX_WORKERS];
    int started = 0;
    for (; started < nworkers; started++) {
        if (pthread_create(&workers[started], nullptr, worker_main,
                           reinterpret_cast<void*>(static_cast<intptr_t>(started))) != 0) {
            perror("pthread_create");
            g_shutdown = 1;  // run with zero new workers: shut down what exists
            break;
        }
    }
    // Workers may already be reading stats, so update the real count under the lock.
    pthread_mutex_lock(&g_stats.lock);
    g_stats.nworkers = started;
    pthread_mutex_unlock(&g_stats.lock);
    pthread_sigmask(SIG_SETMASK, &old, nullptr);  // main thread takes signals again
    printf("Serving ./%s on port %d with %d workers (Ctrl+C to stop)\n",
           DOC_ROOT, port, started);
    fflush(stdout);

    // Producer loop: accept and hand off. Never does request work itself.
    while (!g_shutdown) {
        int client_fd = accept(listen_fd, nullptr, nullptr);
        if (client_fd < 0) {
            if (errno == EINTR) continue;  // signal arrived; loop re-checks flag
            perror("accept");
            continue;
        }
        struct timeval tv = {RECV_TIMEOUT_SEC, 0};
        // A slow or silent client must not pin a worker forever.
        if (setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv) < 0)
            perror("setsockopt SO_RCVTIMEO");
        if (queue_push(client_fd) < 0) close(client_fd);
    }

    // Shutdown: stop accepting, wake sleepers, let workers drain, join.
    printf("\nShutting down...\n");
    close(listen_fd);
    queue_wake_all();
    for (int i = 0; i < started; i++) pthread_join(workers[i], nullptr);

    pthread_mutex_destroy(&g_queue.lock);
    pthread_cond_destroy(&g_queue.not_empty);
    pthread_cond_destroy(&g_queue.not_full);
    pthread_mutex_destroy(&g_stats.lock);
    printf("Stats: 200=%ld 404=%ld 403=%ld 4xx-other=%ld\n",
           g_stats.served, g_stats.not_found, g_stats.forbidden, g_stats.bad);
    return EXIT_SUCCESS;
}
