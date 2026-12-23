# THREADFORGE: Multithreaded HTTP Server (pthread thread pool)

A static HTTP/1.0 file server in C++ that uses a fixed pool of POSIX threads
and a bounded, mutex-protected connection queue. It ships with a live,
interactive dashboard that visualises the thread pool in real time.

## Screenshots

Taken from the running project on Kali Linux.

**Dashboard.** Live counters read from the server's own threads: requests per second, total served, queue depth and busy workers.

![Dashboard](docs/screenshots/01-dashboard.png)

**Thread pipeline under load.** Each dot is a connection going from `accept()` through the bounded queue to a worker thread.

![Pipeline under load](docs/screenshots/02-pipeline-under-load.png)

**All 8 workers busy.** Every worker serves a similar share of the connections (counts shown under the pipeline).

![Workers busy](docs/screenshots/03-workers-busy.png)

**Stress lab.** 1000 requests, 32 at a time: throughput, p50/p95/p99 latency, errors and a latency histogram.

![Stress lab](docs/screenshots/04-stress-lab.png)

**Attack lab.** Path traversal, wrong method, file probing and a connection flood, each with the defence that stops it.

![Attack lab](docs/screenshots/05-attack-lab.png)

**Request console.** Send any GET path and inspect the response.

![Request console](docs/screenshots/06-request-console.png)

**Under the hood.** Flip cards with the design questions and answers.

![Under the hood](docs/screenshots/07-under-the-hood.png)

## Requirements (Kali Linux)

```
sudo apt install build-essential curl apache2-utils   # apache2-utils gives ab
```

## Build

```
make
```

## Run

```
./server 8080 --workers 8
```

Files are served from `./www`. Open **http://localhost:8080/** in Firefox.
Press Ctrl+C to shut down cleanly.

## Desktop app (Kali)

THREADFORGE also runs as a native desktop app: one C++ binary that shows the
dashboard in its own GTK window, with the pthread server running on a
background thread of the same process.

```
sudo apt install libwebkit2gtk-4.1-dev   # one time
./install.sh                             # builds and adds the launcher
```

Then open **THREADFORGE** from the app menu (Development) or the Desktop icon.
Or run it directly with `make app && ./threadforge`. Remove the launcher with
`./install.sh --remove`.

Threads in the desktop build:

```
GTK main thread  -> draws the window (GTK is single-threaded)
server thread    -> server_main(): socket, accept loop (producer)
worker x 8       -> created by server_main(), serve connections
```

Closing the window calls `pthread_kill(server_thread, SIGINT)`, which runs the
exact same clean shutdown as Ctrl+C, then the app joins the server thread.
The GTK thread blocks SIGINT, so a terminal Ctrl+C always reaches the server
thread; the window then closes itself.

If WebKitGTK is not installed, `install.sh` falls back to browser mode
(`launch-browser.sh`): it starts the server and opens Firefox.

## The dashboard

| Section | What it shows |
|---|---|
| Metrics | Live requests/sec, total served, queue depth (0-128), busy workers |
| Pipeline | Animated accept() -> queue -> worker flow; each worker glows when it serves a connection |
| Stress lab | Fire 100-5000 requests from the browser; shows throughput, p50/p95/p99, latency histogram |
| Attack lab | Path traversal, wrong method, file probing and a connection flood, each with the defence that stopped it |
| Console | Send any GET path and inspect status, timing and body |
| Under the hood | Flip cards with the viva answers |

Keyboard: `S` stress test, `A` run every attack, `/` focus the console.

The data comes from `GET /api/stats`, a small JSON endpoint inside
`server.cpp` that reads the queue depth (under the queue mutex) and the
counters (under the stats mutex).

**Demo tip:** run `ab -n 10000 -c 100 http://localhost:8080/` in a terminal
next to the browser. The queue grid fills up and every worker lights up.
Browsers only open about 6 sockets per host, so `ab` is what really
stresses the pool.

## Test

```
curl http://localhost:8080/
curl http://localhost:8080/missing.html          # 404
curl --path-as-is http://localhost:8080/../x     # 403
curl http://localhost:8080/api/stats             # live JSON
ab -n 10000 -c 100 http://localhost:8080/        # load test
./test.sh                                        # all 5 automated tests
```

## Architecture

```
            clients
               |
               v
   +-----------------------+
   |  kernel listen backlog|   (LISTEN_BACKLOG = 128)
   +-----------------------+
               |  accept()
               v
   +-----------------------+
   |  main thread          |   producer: accept + set SO_RCVTIMEO + push
   +-----------------------+
               |  queue_push()  (blocks on not_full when queue is full)
               v
   +-----------------------------------------------+
   |  ConnQueue  [fd][fd][fd] ... (MAX_QUEUE=128)  |
   |  mutex + cond not_empty + cond not_full       |
   +-----------------------------------------------+
        |              |               |   queue_pop() (sleeps on not_empty)
        v              v               v
   +---------+    +---------+     +---------+
   | worker1 |    | worker2 | ... | workerN |   parse request line, send file,
   +---------+    +---------+     +---------+   close(client_fd)
```

## Viva Q&A

1. **Why a thread pool instead of thread-per-connection?**
   Thread-per-connection spawns unlimited threads under load; the pool caps
   them at N, created once in `main()`.

2. **Why mutex + condition variable on the queue?**
   The mutex protects the shared queue fields. `not_empty` puts idle workers
   to sleep so they don't burn CPU; `not_full` makes the producer wait when
   the queue is full.

3. **Why pthread over std::thread?**
   The rubric requires raw pthread system calls.

4. **Why close(client_fd) inside the worker?**
   Each connection is owned by one worker for its full lifetime (see
   `worker_main`); closing it tells the client the response is done.

5. **Why check for '..' in the path?**
   Path traversal: someone could request `/../../etc/passwd`. Any URI
   containing `..`, or the URL-encoded `%2e`, gets 403 in `handle_client`.

6. **How do you shut down cleanly?**
   SIGINT sets `g_shutdown`; the blocked `accept()` returns EINTR and the loop
   exits; `queue_wake_all()` broadcasts to wake workers; they drain the queue
   and return; `main` joins them, closes the socket, destroys the mutexes and
   prints stats. Workers block SIGINT so the signal always hits the main thread.

7. **What happens at 1000 concurrent connections?**
   The queue fills to 128, the producer sleeps on `not_full` and stops calling
   `accept()`, so the rest wait in the kernel listen backlog; workers drain
   the queue as fast as they can.
