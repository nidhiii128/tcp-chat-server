/*
 * TCP Chat Server — server.c
 *
 * Multi-client chat server built on raw POSIX TCP sockets.
 * Each connection gets its own thread; a mutex protects the client registry.
 * Messages are broadcast to every connected client except the sender.
 *
 * Wire protocol: plain text, one message per line ('\n'-terminated).
 * The first line a client sends is its display name.
 *
 * This is the networking core of the application. Browser clients reach it
 * through the Python WebSocket gateway (see ../gateway/).
 *
 * Usage: ./server [port]   (default: 8080)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define DEFAULT_PORT    8080
#define MAX_CLIENTS     64
#define BUFFER_SIZE     1024
#define NAME_LEN        32
#define SEND_TIMEOUT_S  2     /* a client that can't take a message in 2 s is dropped */

typedef struct {
    int                fd;
    char               name[NAME_LEN];
    struct sockaddr_in addr;
    int                dropped;            /* set by broadcast() when sends to it fail */
    char               inbuf[BUFFER_SIZE]; /* bytes received but not yet a full line */
    size_t             inlen;
} Client;

static Client         *clients[MAX_CLIENTS];
static int             client_count = 0;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

/* Registry helpers: the caller must hold `lock`. */
static void registry_add(Client *c)
{
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (!clients[i]) { clients[i] = c; client_count++; return; }
    }
}

static void registry_remove(int fd)
{
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i] && clients[i]->fd == fd) {
            clients[i] = NULL; client_count--; return;
        }
    }
}

/*
 * Message framing.
 * TCP is a byte stream, not a message stream: one recv() may return half a
 * line, or several lines at once. So bytes are collected in c->inbuf and
 * handed out one '\n'-terminated line at a time; whatever follows the first
 * newline stays buffered for the next call. A line longer than the buffer is
 * cut at BUFFER_SIZE bytes and delivered as its own message.
 *
 * Only the client's own thread touches inbuf, so no lock is needed here.
 * Returns the line length (without "\r\n"), or -1 if the peer closed or failed.
 */
static int read_line(Client *c, char *out, size_t outsz)
{
    for (;;) {
        char *nl = memchr(c->inbuf, '\n', c->inlen);
        if (nl || c->inlen == sizeof(c->inbuf)) {
            size_t used = nl ? (size_t)(nl - c->inbuf) + 1 : c->inlen;
            size_t len  = nl ? used - 1 : used;
            if (len > 0 && c->inbuf[len - 1] == '\r') len--;
            if (len >= outsz) len = outsz - 1;

            memcpy(out, c->inbuf, len);
            out[len] = '\0';
            memmove(c->inbuf, c->inbuf + used, c->inlen - used);
            c->inlen -= used;
            return (int)len;
        }

        ssize_t n = recv(c->fd, c->inbuf + c->inlen, sizeof(c->inbuf) - c->inlen, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;              /* 0 = orderly close, <0 = error */
        c->inlen += (size_t)n;
    }
}

/* send() may accept only part of the buffer, so keep going until all of it is sent. */
static int send_all(int fd, const char *buf, size_t len)
{
    while (len > 0) {
        ssize_t n = send(fd, buf, len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;              /* error, or SO_SNDTIMEO expired */
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

/*
 * Send msg to every client except the sender.
 *
 * The lock is held for the whole loop so that no Client can be removed and
 * freed while we are using it, and so that two broadcasts never interleave
 * their bytes on the same socket.
 *
 * Holding a lock during I/O has a cost: if one client stops reading, its
 * kernel send buffer fills up and send() blocks, stalling every broadcast.
 * To bound that, every client socket has a send timeout (SO_SNDTIMEO). When a
 * send fails or times out, the client is marked dropped and shut down; its own
 * thread then sees recv() return 0 and does the normal cleanup.
 */
static void broadcast(const char *msg, int sender_fd)
{
    size_t len = strlen(msg);

    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        Client *c = clients[i];
        if (!c || c->fd == sender_fd || c->dropped) continue;
        if (send_all(c->fd, msg, len) < 0) {
            fprintf(stderr, "[!] dropping slow or dead client '%s'\n", c->name);
            c->dropped = 1;
            shutdown(c->fd, SHUT_RDWR);
        }
    }
    pthread_mutex_unlock(&lock);
}

static void *handle_client(void *arg)
{
    Client *c = (Client *)arg;
    char    name[NAME_LEN];
    char    line[BUFFER_SIZE + 1];
    char    msg[BUFFER_SIZE + NAME_LEN + 16];
    int     joined = 0;

    /* First line: display name */
    int n = read_line(c, name, sizeof(name));
    if (n < 0) goto cleanup;
    if (n == 0) strcpy(name, "Anonymous");

    pthread_mutex_lock(&lock);          /* broadcast() may read c->name */
    strcpy(c->name, name);
    pthread_mutex_unlock(&lock);
    joined = 1;

    printf("[+] '%s' from %s\n", name, inet_ntoa(c->addr.sin_addr));
    snprintf(msg, sizeof(msg), "*** %s joined ***\n", name);
    broadcast(msg, c->fd);

    while ((n = read_line(c, line, sizeof(line))) >= 0) {
        if (n == 0) continue;           /* ignore empty lines */
        printf("[%s] %s\n", name, line);
        snprintf(msg, sizeof(msg), "[%s] %s\n", name, line);
        broadcast(msg, c->fd);
    }

cleanup:
    if (joined) {
        printf("[-] '%s' left\n", name);
        snprintf(msg, sizeof(msg), "*** %s left ***\n", name);
        broadcast(msg, c->fd);
    }
    /* Remove from the registry BEFORE close(): once closed, the OS may reuse
     * this fd number for a new client, and a stale entry would get its messages. */
    pthread_mutex_lock(&lock);
    registry_remove(c->fd);
    pthread_mutex_unlock(&lock);
    close(c->fd);
    free(c);
    return NULL;
}

int main(int argc, char *argv[])
{
    int port = (argc == 2) ? atoi(argv[1]) : DEFAULT_PORT;

    /* Writing to a socket whose peer has gone raises SIGPIPE, which kills the
     * process by default. Ignore it; send() then just fails with EPIPE.
     * (MSG_NOSIGNAL on each send does the same; this also covers other writes.) */
    signal(SIGPIPE, SIG_IGN);

    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) { perror("socket"); return 1; }

    int opt = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = INADDR_ANY,
        .sin_port = htons(port)
    };
    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { perror("bind"); return 1; }
    if (listen(sfd, 10) < 0) { perror("listen"); return 1; }

    setvbuf(stdout, NULL, _IOLBF, 0);   /* line-buffered logs, so `docker logs` shows them */
    printf("Chat server on port %d (max %d clients)\n", port, MAX_CLIENTS);

    while (1) {
        struct sockaddr_in caddr;
        socklen_t clen = sizeof(caddr);
        int cfd = accept(sfd, (struct sockaddr *)&caddr, &clen);
        if (cfd < 0) { perror("accept"); continue; }

        pthread_mutex_lock(&lock);
        int full = (client_count >= MAX_CLIENTS);
        pthread_mutex_unlock(&lock);
        if (full) {
            const char *m = "Server full.\n";
            send(cfd, m, strlen(m), MSG_NOSIGNAL);
            close(cfd);
            continue;
        }

        struct timeval tv = { .tv_sec = SEND_TIMEOUT_S, .tv_usec = 0 };
        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        Client *client = calloc(1, sizeof(Client));
        if (!client) { close(cfd); continue; }
        client->fd = cfd;
        client->addr = caddr;

        pthread_mutex_lock(&lock);
        registry_add(client);
        pthread_mutex_unlock(&lock);

        pthread_t tid;
        int err = pthread_create(&tid, NULL, handle_client, client);
        if (err != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(err));
            pthread_mutex_lock(&lock);
            registry_remove(cfd);
            pthread_mutex_unlock(&lock);
            close(cfd);
            free(client);
            continue;
        }
        pthread_detach(tid);
    }
    close(sfd);
    return 0;
}
