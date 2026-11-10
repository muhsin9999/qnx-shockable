/*
 * sse.h - tiny HTTP server: serves the monitor page and a Server-Sent
 * Events stream (/events). Portable POSIX (pthreads + sockets), used both
 * by the QNX telemetry process and the Linux replay tool.
 */
#ifndef SSE_H
#define SSE_H

#include <stddef.h>

/* Start the server on the given TCP port, serving page_path at "/".
 * Returns 0 on success. Runs in its own threads. */
int sse_start(int port, const char *page_path);

/* Queue one event for every connected browser (non-blocking, drops the
 * oldest events if a browser falls behind). data must be one line of JSON. */
void sse_publish(const char *event, const char *data);

/* Optional handler for GET /api/... requests (target is the path with any
 * query string). Writes a JSON body into out and returns an HTTP status. */
typedef int (*sse_api_fn)(const char *target, char *out, size_t n);
void sse_set_api(sse_api_fn fn);

#endif
