// relay-server.cpp
// This file demonstrates a simple relay server using libevent and e4pipe.
// Three threads are launched:
//   1) server – accepts two connections (receiver first, then sender) and forwards data.
//   2) writer – connects to the server and splices data from /dev/random into the socket.
//   3) reader – connects to the server and reads data into /dev/null.
// The code is intentionally minimal and focuses on the core logic.

#include <event2/event.h>
#include <event2/listener.h>
#include <event2/buffer.h>
#include <event2/util.h>
#include <event2/bufferevent.h>

#include "e4pipe/pipeevent.h"

#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdexcept>

#include <thread>
#include <future>
#include <chrono>

// -----------------------------------------------------------------------------
// Server side – accepts two connections and forwards data from sender to receiver.
// -----------------------------------------------------------------------------

struct server_state
{
    struct event_base *base;
    struct pipeevent *receiver;
    struct pipeevent *sender;
    int sender_eof;
    size_t hi;
    size_t lo;
};

void pump(server_state *s);

static void reset_session(server_state *s, const char *why)
{
    (void)why;
    if (s->sender)
    {
        pipeevent_free(s->sender);
        s->sender = NULL;
    }
    if (s->receiver)
    {
        pipeevent_free(s->receiver);
        s->receiver = NULL;
    }
    s->sender_eof = 0;
}

static void receiver_writecb(struct pipeevent *pev, void *ctx)
{
    (void)pev;
    server_state *s = (server_state *)ctx;
    pump(s);
}

static void receiver_eventcb(struct pipeevent *pev, short what, void *ctx)
{
    (void)pev;
    server_state *s = (server_state *)ctx;
    if (what & PEV_EVENT_ERROR)
    {
        perror("receiver error");
        reset_session(s, "receiver_error");
    }
}

static void sender_readcb(struct pipeevent *pev, void *ctx)
{
    (void)pev;
    server_state *s = (server_state *)ctx;
    pump(s);
}

static void sender_eventcb(struct pipeevent *pev, short what, void *ctx)
{
    server_state *s = (server_state *)ctx;
    if (what & PEV_EVENT_ERROR)
    {
        perror("sender error");
        reset_session(s, "sender_error");
        return;
    }
    if (what & PEV_EVENT_EOF)
    {
        s->sender_eof = 1;
        pipeevent_disable(pev, EV_READ);
        pump(s);
    }
}

void pump(server_state *s)
{
    if (!s->sender || !s->receiver)
        return;

    for (;;)
    {
        int progress = 0;
        size_t out_len = infinitypipe_get_length(pipeevent_get_output(s->receiver));
        if (!s->sender_eof)
        {
            if (out_len > s->hi)
                pipeevent_disable(s->sender, EV_READ);
            else if (out_len < s->lo)
                pipeevent_enable(s->sender, EV_READ);
        }
        for (;;)
        {
            auto in = pipeevent_get_input(s->sender);
            auto out = pipeevent_get_output(s->receiver);
            ssize_t m = infinitypipe_move(out, in, INFINITYPIPE_MAX_SPLICE_AT_ONCE);
            if (m > 0)
            {
                progress = 1;
                pipeevent_enable(s->receiver, EV_WRITE);
                continue;
            }
            if (m < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            if (m == 0)
                break;
            perror("move input->output");
            reset_session(s, "move_error");
            return;
        }
        if (s->sender_eof)
        {
            size_t in_len = infinitypipe_get_length(pipeevent_get_input(s->sender));
            size_t out_len2 = infinitypipe_get_length(pipeevent_get_output(s->receiver));
            if (in_len == 0 && out_len2 == 0)
            {
                shutdown(pipeevent_get_fd(s->receiver), SHUT_WR);
                pipeevent_free(s->sender);
                s->sender = NULL;
                pipeevent_free(s->receiver);
                s->receiver = NULL;
                s->sender_eof = 0;
                return;
            }
        }
        if (!progress)
            break;
    }
}

static void on_accept(struct evconnlistener *lev, evutil_socket_t fd,
                      struct sockaddr *addr, int socklen, void *ctx)
{
    (void)lev;
    (void)addr;
    (void)socklen;
    server_state *s = (server_state *)ctx;
    if (!s->receiver)
    {
        s->receiver = pipeevent_socket_new(s->base, fd, PEV_OPT_CLOSE_ON_FREE);
        if (!s->receiver)
        {
            perror("pipeevent_socket_new(receiver)");
            evutil_closesocket(fd);
            return;
        }
        pipeevent_setcb(s->receiver, NULL, receiver_writecb, receiver_eventcb, s);
        fprintf(stderr, "receiver connected (fd=%d)\n", fd);
        return;
    }
    if (!s->sender)
    {
        s->sender = pipeevent_socket_new(s->base, fd, PEV_OPT_CLOSE_ON_FREE);
        if (!s->sender)
        {
            perror("pipeevent_socket_new(sender)");
            evutil_closesocket(fd);
            return;
        }
        pipeevent_setcb(s->sender, sender_readcb, NULL, sender_eventcb, s);
        pipeevent_enable(s->sender, EV_READ);
        s->sender_eof = 0;
        fprintf(stderr, "sender connected (fd=%d)\n", fd);
        return;
    }
    fprintf(stderr, "extra client rejected\n");
    evutil_closesocket(fd);
}

// -----------------------------------------------------------------------------
// Writer side – splices data from /dev/random into the socket.
// -----------------------------------------------------------------------------

struct writer_state
{
    struct event_base *base;
    struct pipeevent *pev;
    int in_fd;
    int eof;
    struct event *ev_read_file;
};

static void writer_read_file(evutil_socket_t fd, short what, void *ctx)
{
    (void)fd;
    (void)what;
    writer_state *s = (writer_state *)ctx;
    static const auto sz = 8 * 1024 * 1024;
    pipeevent_enable(s->pev, EV_WRITE);
    for (;;)
    {
        struct infinitypipe *outp = pipeevent_get_output(s->pev);
        ssize_t m = infinitypipe_splice_in(outp, s->in_fd, sz);
        if (m > 0)
        {
            // если все записали
            if (m == sz)
                break;
            else
                continue;
        }
        if (m < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        if (m == 0)
        {
            s->eof = 1;
            event_del(s->ev_read_file);
            break;
        }
        perror("writer splice");
        break;
    }
}

static void writer_writecb(struct pipeevent *pev, void *ctx)
{
    (void)pev;
    writer_state *s = (writer_state *)ctx;
    /* сокет записал данные, можем читать ещё из /dev/random */
    if (!s->eof)
    {
        event_add(s->ev_read_file, NULL);
    }
}

static void writer_eventcb(struct pipeevent *pev, short what, void *ctx)
{
    (void)pev;
    writer_state *s = (writer_state *)ctx;
    if (what & PEV_EVENT_ERROR)
    {
        perror("writer event error");
    }
}

// -----------------------------------------------------------------------------
// Reader side – reads data from the server into /dev/null.
// -----------------------------------------------------------------------------

struct reader_state
{
    struct event_base *base;
    struct pipeevent *pev;
    int out_fd;
    int eof;
    size_t bytes_written;                                 // сколько уже записано
    std::chrono::steady_clock::time_point last_print;    // когда печатали последний раз
};

static void reader_readcb(struct pipeevent *pev, void *ctx)
{
    reader_state *s = (reader_state *)ctx;
    for (;;)
    {
        /* 8 MiB – это лимит, который не мешает измерениям */
        ssize_t n = infinitypipe_splice_out(pipeevent_get_input(s->pev),
                                           s->out_fd,
                                           8u * 1024u * 1024u);
        if (n > 0)
        {
            s->bytes_written += (size_t)n;
            auto now = std::chrono::steady_clock::now();
            if (now - s->last_print >= std::chrono::seconds(5))
            {
                double elapsed = std::chrono::duration<double>(now - s->last_print).count();
                double mbps = (double)s->bytes_written / (1024.0 * 1024.0) / elapsed;
                fprintf(stderr,
                        "speed: %.3f MB/s (last 5 s, %zu bytes)\n",
                        mbps, s->bytes_written);
                s->bytes_written = 0;
                s->last_print = now;
            }
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        if (n == 0)
        {
            if (s->eof)
            {
                double total_mb = (double)s->bytes_written / (1024.0 * 1024.0);
                fprintf(stderr,
                        "reader finished, total bytes: %zu (%.3f MiB)\n",
                        s->bytes_written, total_mb);
                event_base_loopexit(s->base, NULL);
            }
            break;
        }
        perror("reader splice");
        break;
    }
}

static void reader_eventcb(struct pipeevent *pev, short what, void *ctx)
{
    (void)pev;
    reader_state *s = (reader_state *)ctx;
    if (what & PEV_EVENT_ERROR)
    {
        perror("reader event error");
    }
    if (what & PEV_EVENT_EOF)
    {
        s->eof = 1;
        pipeevent_disable(s->pev, EV_READ);
    }
}

// -----------------------------------------------------------------------------
// Main – launches three threads.
// -----------------------------------------------------------------------------

int main(int argc, char **argv)
{
    int port = 5555;
    if (argc >= 2)
    {
        port = atoi(argv[1]);
    }

    std::promise<bool> ready;
    std::shared_future<bool> ready_future = ready.get_future().share();
    std::promise<void> reader_connected;
    std::shared_future<void> reader_connected_future = reader_connected.get_future().share();

    // Server thread
    std::thread server_thread([&]()
                              {
        server_state s;
        memset(&s, 0, sizeof(s));
        s.hi = 16u * 1024u * 1024u;
        s.lo = 8u * 1024u * 1024u;
        s.base = event_base_new();
        if (!s.base) {
            fprintf(stderr, "event_base_new failed\n");
            return;
        }
        struct sockaddr_in sin;
        memset(&sin, 0, sizeof(sin));
        sin.sin_family = AF_INET;
        sin.sin_addr.s_addr = htonl(0);
        sin.sin_port = htons((uint16_t)port);
        struct evconnlistener *lev = evconnlistener_new_bind(s.base, on_accept, &s,
            LEV_OPT_REUSEABLE | LEV_OPT_CLOSE_ON_FREE, 16, (struct sockaddr *)&sin, sizeof(sin));
        if (!lev) {
            perror("evconnlistener_new_bind");
            event_base_free(s.base);
            return;
        }
        fprintf(stderr, "server listening on 0.0.0.0:%d\n", port);
        ready.set_value(true); // signal that server is ready
        event_base_dispatch(s.base);
        evconnlistener_free(lev);
        reset_session(&s, "shutdown");
        event_base_free(s.base); });

    // Writer thread
    std::thread writer_thread([&, ready_future, reader_connected_future]() {
        ready_future.wait(); // wait until server ready
        reader_connected_future.wait(); // ensure reader connected first
        try {
            reader_connected_future.get();
        } catch (const std::exception &ex) {
            fprintf(stderr, "writer abort: reader failed to connect: %s\n", ex.what());
            return;
        }

        int in_fd = open("/dev/random", O_RDONLY);
        if (in_fd < 0) {
            perror("open /dev/random");
            return;
        }
        int sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock < 0) {
            perror("socket");
            close(in_fd);
            return;
        }
        struct sockaddr_in sin;
        memset(&sin, 0, sizeof(sin));
        sin.sin_family = AF_INET;
        sin.sin_port = htons((uint16_t)port);
        sin.sin_addr.s_addr = htonl(0x7f000001); // 127.0.0.1
        if (connect(sock, (struct sockaddr *)&sin, sizeof(sin)) != 0) {
            perror("connect");
            close(sock);
            close(in_fd);
            return;
        }
        fprintf(stderr, "writer connected (%d)\n", sock);
        struct event_base *base = event_base_new();
        if (!base) {
            fprintf(stderr, "event_base_new failed (writer)\n");
            close(sock);
            close(in_fd);
            return;
        }
        struct pipeevent *pev = pipeevent_socket_new(base, sock, PEV_OPT_CLOSE_ON_FREE);
        if (!pev) {
            perror("pipeevent_socket_new writer");
            event_base_free(base);
            close(in_fd);
            return;
        }
        writer_state ws;
        memset(&ws, 0, sizeof(ws));
        ws.base = base;
        ws.pev = pev;
        ws.in_fd = in_fd;
        ws.eof = 0;
        
        ws.ev_read_file = event_new(base, in_fd, EV_READ | EV_PERSIST, writer_read_file, &ws);
        if (!ws.ev_read_file) {
            fprintf(stderr, "event_new failed (writer)\n");
            pipeevent_free(pev);
            event_base_free(base);
            close(in_fd);
            return;
        }
        event_add(ws.ev_read_file, NULL);
        
        pipeevent_setcb(pev, NULL, writer_writecb, writer_eventcb, &ws);
        pipeevent_enable(pev, EV_WRITE);
        
        event_base_dispatch(base);
        
        event_free(ws.ev_read_file);
        pipeevent_free(pev);
        event_base_free(base);
        close(in_fd); });

    // Reader thread
    std::thread reader_thread([&, ready_future]()
                              {
        ready_future.wait(); // wait until server ready
        bool reader_notified = false;
        auto notify_reader = [&](bool success, const char *msg) {
            if (reader_notified)
                return;
            if (success) {
                reader_connected.set_value();
            } else {
                reader_connected.set_exception(std::make_exception_ptr(std::runtime_error(msg ? msg : "reader failed")));
            }
            reader_notified = true;
        };

        int out_fd = open("/dev/null", O_WRONLY);
        if (out_fd < 0) {
            perror("open /dev/null");
            notify_reader(false, "open /dev/null");
            return;
        }
        int sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock < 0) {
            perror("socket");
            close(out_fd);
            notify_reader(false, "socket");
            return;
        }
        struct sockaddr_in sin;
        memset(&sin, 0, sizeof(sin));
        sin.sin_family = AF_INET;
        sin.sin_port = htons((uint16_t)port);
        sin.sin_addr.s_addr = htonl(0x7f000001); // 127.0.0.1
        if (connect(sock, (struct sockaddr *)&sin, sizeof(sin)) != 0) {
            perror("connect");
            close(sock);
            close(out_fd);
            notify_reader(false, "connect");
            return;
        }
        fprintf(stderr, "reader connected (%d)\n", sock);
        notify_reader(true, nullptr);

        struct event_base *base = event_base_new();
        if (!base) {
            fprintf(stderr, "event_base_new failed (reader)\n");
            close(sock);
            close(out_fd);
            return;
        }
        struct pipeevent *pev = pipeevent_socket_new(base, sock, PEV_OPT_CLOSE_ON_FREE);
        if (!pev) {
            perror("pipeevent_socket_new reader");
            event_base_free(base);
            close(out_fd);
            return;
        }
        reader_state rs;
        memset(&rs, 0, sizeof(rs));
        rs.base = base;
        rs.pev = pev;
        rs.out_fd = out_fd;
        rs.eof = 0;
        rs.last_print = std::chrono::steady_clock::now();
        pipeevent_setcb(pev, reader_readcb, NULL, reader_eventcb, &rs);
        pipeevent_enable(pev, EV_READ);
        event_base_dispatch(base);
        pipeevent_free(pev);
        event_base_free(base);
        close(out_fd); });

    server_thread.join();
    writer_thread.join();
    reader_thread.join();
    return 0;
}
