/*
 * sse.c - see sse.h.
 *
 * Events go into a ring buffer guarded by a mutex; each browser connection
 * has its own thread that waits on a condition variable and writes the
 * events it has not seen yet. Publishing never blocks on the network, so a
 * slow or stalled browser can never hold up the caller.
 */
#define _POSIX_C_SOURCE 200809L
#include "sse.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define RING     1024
#define EVLEN    2048

static char     ring[RING][EVLEN];
static uint64_t head;                 /* sequence number of the next event */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  cv = PTHREAD_COND_INITIALIZER;
static const char *page;

void sse_publish(const char *event, const char *data)
{
    pthread_mutex_lock(&mu);
    snprintf(ring[head % RING], EVLEN, "event: %s\ndata: %s\n\n", event, data);
    head++;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mu);
}

static int write_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static void serve_page(int fd)
{
    FILE *f = fopen(page, "rb");
    if (!f) {
        const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        write_all(fd, nf, strlen(nf));
        return;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char hdr[256];
    int h = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                     "Content-Length: %ld\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", len);
    write_all(fd, hdr, (size_t)h);
    char buf[4096];
    size_t r;
    while ((r = fread(buf, 1, sizeof buf, f)) > 0)
        if (write_all(fd, buf, r) < 0) break;
    fclose(f);
}

static void serve_events(int fd)
{
    const char *hdr = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                      "Cache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n"
                      "Connection: keep-alive\r\n\r\n";
    if (write_all(fd, hdr, strlen(hdr)) < 0) return;
    pthread_mutex_lock(&mu);
    uint64_t seen = head;
    pthread_mutex_unlock(&mu);
    char out[EVLEN * 8];
    for (;;) {
        size_t n = 0;
        pthread_mutex_lock(&mu);
        while (seen == head)
            pthread_cond_wait(&cv, &mu);
        if (head - seen > RING) seen = head - RING;          /* fell behind: skip */
        while (seen < head && n + EVLEN < sizeof out) {
            size_t l = strlen(ring[seen % RING]);
            memcpy(out + n, ring[seen % RING], l);
            n += l;
            seen++;
        }
        pthread_mutex_unlock(&mu);
        if (write_all(fd, out, n) < 0) return;
    }
}

static void *client(void *arg)
{
    int fd = (int)(intptr_t)arg;
    char req[1024];
    ssize_t r = recv(fd, req, sizeof req - 1, 0);
    if (r > 0) {
        req[r] = 0;
        if (strncmp(req, "GET /events", 11) == 0) serve_events(fd);
        else if (strncmp(req, "GET / ", 6) == 0 || strncmp(req, "GET /index.html", 15) == 0) serve_page(fd);
        else {
            const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            write_all(fd, nf, strlen(nf));
        }
    }
    close(fd);
    return NULL;
}

static void *acceptor(void *arg)
{
    int ls = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(ls, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR) continue;
            continue;
        }
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        pthread_t t;
        if (pthread_create(&t, NULL, client, (void *)(intptr_t)fd) == 0)
            pthread_detach(t);
        else
            close(fd);
    }
    return NULL;
}

int sse_start(int port, const char *page_path)
{
    page = page_path;
    signal(SIGPIPE, SIG_IGN);
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) return -1;
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(ls, (struct sockaddr *)&a, sizeof a) < 0 || listen(ls, 8) < 0) {
        close(ls);
        return -1;
    }
    pthread_t t;
    if (pthread_create(&t, NULL, acceptor, (void *)(intptr_t)ls) != 0) return -1;
    pthread_detach(t);
    return 0;
}
