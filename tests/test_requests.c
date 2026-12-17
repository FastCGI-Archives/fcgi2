/*
 * Tests of the handling of requests, with a FastCGI application (built on
 * libfcgi) in a child process and a minimal FastCGI client that sends hand
 * made records:
 *
 *  - the body of a request that the application does not read is discarded,
 *    and does not take the place of the next request on a persistent
 *    connection;
 *  - the size of the parameters can be limited with FCGI_MAX_PARAMS_SIZE;
 *  - a parameter that announces about 2 GB neither allocates the memory nor
 *    kills the application, also when the memory is limited;
 *  - an invalid FCGI_MAX_PARAMS_SIZE is an error of FCGX_Init().
 *
 * Unix only: UNIX domain sockets, fork().
 */

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fcgiapp.h"
#include "fastcgi.h"

static int checks, failures;

#define CHECK(cond, ...) do { \
    checks++; \
    if (!(cond)) { \
        failures++; \
        printf("not ok - line %d: ", __LINE__); \
        printf(__VA_ARGS__); \
        printf("\n"); \
    } \
} while (0)

/* ---------------------------------------------------------------- client */

typedef struct {
    unsigned char *data;
    size_t len, cap;
} Buf;

static void buf_add(Buf *b, const void *p, size_t n)
{
    if (b->len + n > b->cap) {
        b->cap = (b->len + n) * 2 + 1024;
        b->data = realloc(b->data, b->cap);
        if (b->data == NULL) {
            perror("realloc");
            exit(99);
        }
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
}

static void add_record(Buf *b, int type, const void *body, size_t len)
{
    unsigned char h[8] = { 1, (unsigned char) type, 0, 1,
                           (unsigned char) (len >> 8), (unsigned char) len, 0, 0 };
    buf_add(b, h, 8);
    buf_add(b, body, len);
}

/* A stream of records of the given type, terminated by an empty record. */
static void add_stream(Buf *b, int type, const void *data, size_t len)
{
    const unsigned char *p = data;
    while (len > 0) {
        size_t n = len > 8000 ? 8000 : len;
        add_record(b, type, p, n);
        p += n;
        len -= n;
    }
    add_record(b, type, "", 0);
}

static void add_length(Buf *b, size_t n)
{
    if (n < 128) {
        unsigned char c = (unsigned char) n;
        buf_add(b, &c, 1);
    } else {
        unsigned char c[4] = { (unsigned char) (n >> 24 | 0x80), (unsigned char) (n >> 16),
                               (unsigned char) (n >> 8), (unsigned char) n };
        buf_add(b, c, 4);
    }
}

static void add_param(Buf *b, const char *name, const char *value, size_t vlen)
{
    add_length(b, strlen(name));
    add_length(b, vlen);
    buf_add(b, name, strlen(name));
    buf_add(b, value, vlen);
}

static int connect_to(const char *path)
{
    struct sockaddr_un sa;
    int i;

    socklen_t len = sizeof(sa);

    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", path);
    if (path[0] == '@') {
        /* An abstract address: the name starts with a null byte. */
        sa.sun_path[0] = '\0';
        len = (socklen_t) (offsetof(struct sockaddr_un, sun_path) + strlen(path));
    }
    for (i = 0; i < 50; i++) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd >= 0 && connect(fd, (struct sockaddr *) &sa, len) == 0) {
            return fd;
        }
        if (fd >= 0) {
            close(fd);
        }
        usleep(100000);
    }
    return -1;
}

enum { RESP_OK = 1, RESP_CLOSED = 0, RESP_TIMEOUT = -1 };

typedef struct {
    int status;
    char out[4096];
} Response;

/*
 * Sends a whole request and reads the response up to the end of the
 * request.  The reading and the writing are not done at the same time: the
 * application never answers before it has read what it needs, and what it
 * does not read it discards, so the writes complete.
 */
static void send_request(int fd, const void *params, size_t plen,
                         const void *body, size_t blen, int keep, Response *r)
{
    Buf b = { NULL, 0, 0 };
    unsigned char begin[8] = { 0, 1, (unsigned char) (keep ? FCGI_KEEP_CONN : 0), 0, 0, 0, 0, 0 };
    size_t pos = 0, have = 0, outlen = 0;
    static unsigned char in[1 << 16];

    r->status = RESP_TIMEOUT;
    r->out[0] = '\0';

    add_record(&b, FCGI_BEGIN_REQUEST, begin, 8);
    add_stream(&b, FCGI_PARAMS, params, plen);
    add_stream(&b, FCGI_STDIN, body, blen);

    for (;;) {
        struct pollfd p;
        p.fd = fd;
        p.events = POLLIN | (pos < b.len ? POLLOUT : 0);
        p.revents = 0;
        if (poll(&p, 1, 5000) <= 0) {
            r->status = RESP_TIMEOUT;
            break;
        }
        if (p.revents & POLLOUT) {
            ssize_t n = send(fd, b.data + pos, b.len - pos, MSG_NOSIGNAL);
            if (n < 0) {
                r->status = RESP_CLOSED;
                break;
            }
            pos += (size_t) n;
        }
        if (p.revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = recv(fd, in + have, sizeof(in) - have, 0);
            size_t used = 0;
            int done = 0;
            if (n <= 0) {
                r->status = RESP_CLOSED;
                break;
            }
            have += (size_t) n;
            while (have - used >= 8) {
                size_t clen = (size_t) (in[used + 4] << 8 | in[used + 5]);
                size_t padlen = in[used + 6];
                if (have - used < 8 + clen + padlen) {
                    break;
                }
                if (in[used + 1] == FCGI_STDOUT && outlen + clen < sizeof(r->out)) {
                    memcpy(r->out + outlen, in + used + 8, clen);
                    outlen += clen;
                    r->out[outlen] = '\0';
                } else if (in[used + 1] == FCGI_END_REQUEST) {
                    done = 1;
                }
                used += 8 + clen + padlen;
            }
            memmove(in, in + used, have - used);
            have -= used;
            if (done) {
                r->status = RESP_OK;
                break;
            }
        }
    }
    free(b.data);
}

/* The number printed by the application, after the headers; -1 if none. */
static long answer(const Response *r)
{
    const char *p;
    if (r->status != RESP_OK || (p = strstr(r->out, "\r\n\r\n")) == NULL) {
        return -1;
    }
    return strtol(p + 4, NULL, 10);
}

/* A request with a few parameters and DATA of the given size. */
static void simple_request(int fd, size_t datalen, const void *body, size_t blen,
                           int keep, Response *r)
{
    Buf params = { NULL, 0, 0 };
    char *data = malloc(datalen + 1);

    memset(data, 'x', datalen);
    add_param(&params, "REQUEST_METHOD", "POST", 4);
    if (datalen > 0) {
        add_param(&params, "DATA", data, datalen);
    }
    send_request(fd, params.data, params.len, body, blen, keep, r);
    free(params.data);
    free(data);
}

/* ---------------------------------------------------------------- server */

typedef struct {
    pid_t pid;
    char path[108];
    char error[256];
} Server;

/*
 * Starts an application, in a child process.  It answers each request with
 * a counter, and never reads the body of the requests.
 *
 *   max_params   value of FCGI_MAX_PARAMS_SIZE, or NULL
 *   limit_memory limits the address space of the application (bytes), or 0
 */
static int use_abstract_address;

static void start_server(Server *s, const char *max_params, rlim_t limit_memory)
{
    static int number;
    char dir[] = "/tmp/fcgitestXXXXXX";
    int fds[2];
    char answer_buf[256];
    ssize_t n;

    memset(s, 0, sizeof(*s));
    if (pipe(fds) != 0 || (!use_abstract_address && mkdtemp(dir) == NULL)) {
        perror("setup");
        exit(99);
    }
    if (use_abstract_address) {
        snprintf(s->path, sizeof(s->path), "@fcgitest-%d-%d", (int) getpid(), number++);
    } else {
        snprintf(s->path, sizeof(s->path), "%s/s%d.sock", dir, number++);
    }

    s->pid = fork();
    if (s->pid < 0) {
        perror("fork");
        exit(99);
    }
    if (s->pid == 0) {
        FCGX_Request request;
        int sock, rc, count = 0;

        close(fds[0]);
        alarm(120);                 /* never outlive the test */
        if (max_params != NULL) {
            setenv("FCGI_MAX_PARAMS_SIZE", max_params, 1);
        }
        rc = FCGX_Init();
        if (rc != 0) {
            dprintf(fds[1], "ERROR: FCGX_Init returned %d\n", rc);
            _exit(3);
        }
        sock = FCGX_OpenSocket(s->path, 5);
        if (sock < 0 || FCGX_InitRequest(&request, sock, 0) != 0) {
            dprintf(fds[1], "ERROR: cannot listen\n");
            _exit(3);
        }
        if (limit_memory != 0) {
            struct rlimit rl;
            rl.rlim_cur = rl.rlim_max = limit_memory;
            if (setrlimit(RLIMIT_AS, &rl) != 0) {
                dprintf(fds[1], "ERROR: setrlimit\n");
                _exit(3);
            }
        }
        dprintf(fds[1], "READY\n");
        close(fds[1]);
        while (FCGX_Accept_r(&request) >= 0) {
            FCGX_FPrintF(request.out, "Content-Type: text/plain\r\n\r\n%d\n", ++count);
            FCGX_Finish_r(&request);
        }
        _exit(0);
    }

    close(fds[1]);
    n = read(fds[0], answer_buf, sizeof(answer_buf) - 1);
    close(fds[0]);
    answer_buf[n > 0 ? n : 0] = '\0';
    if (strncmp(answer_buf, "READY", 5) != 0) {
        snprintf(s->error, sizeof(s->error), "%s", answer_buf);
        waitpid(s->pid, NULL, 0);
        s->pid = 0;
    }
}

static int server_alive(Server *s)
{
    return s->pid != 0 && waitpid(s->pid, NULL, WNOHANG) == 0;
}

static void stop_server(Server *s)
{
    if (s->pid != 0) {
        kill(s->pid, SIGKILL);
        waitpid(s->pid, NULL, 0);
        s->pid = 0;
    }
    if (s->path[0] != '\0' && s->path[0] != '@') {
        char *slash = strrchr(s->path, '/');
        unlink(s->path);
        if (slash != NULL) {
            *slash = '\0';
            rmdir(s->path);
        }
        s->path[0] = '\0';
    }
}

/* One request on its own connection: the number answered, or -1. */
static long ask(Server *s, size_t datalen)
{
    Response r;
    int fd = connect_to(s->path);
    long n;

    if (fd < 0) {
        return -1;
    }
    simple_request(fd, datalen, "", 0, 0, &r);
    n = answer(&r);
    close(fd);
    return n;
}

/* A request whose only parameter announces a value of about 2 GB. */
static int ask_evil(Server *s)
{
    Buf params = { NULL, 0, 0 };
    Response r;
    int fd = connect_to(s->path);
    unsigned char c = 1;
    unsigned char len[4] = { 0xff, 0xff, 0xff, 0xf0 };  /* 0x7ffffff0 | 0x80000000 */

    if (fd < 0) {
        return -1;
    }
    buf_add(&params, &c, 1);
    buf_add(&params, len, 4);
    buf_add(&params, "A", 1);
    send_request(fd, params.data, params.len, "", 0, 0, &r);
    free(params.data);
    close(fd);
    return answer(&r) >= 0;
}

/* ----------------------------------------------------------------- tests */

static void test_unread_body(void)
{
    /* Some bodies are bigger than the buffers, so that the data is still
       on the connection when the response is sent and the client sends the
       next request immediately: it used to be taken for the end of the
       previous body, from time to time. */
    static const size_t sizes[] = { 40000, 100, 7, 0, 200000, 5, 1, 300000, 2 };
    Server s;
    int fd, round, i, requests = 0, wrong = 0, failed = 0;
    long last = 0;
    char *body = malloc(300000);
    Response r;

    memset(body, 'x', 300000);
    start_server(&s, NULL, 0);
    CHECK(s.pid != 0, "the application starts: %s", s.error);
    if (s.pid == 0) {
        free(body);
        return;
    }
    fd = connect_to(s.path);
    for (round = 0; round < 8 && !failed; round++) {
        for (i = 0; i < (int) (sizeof(sizes) / sizeof(sizes[0])); i++) {
            long n;
            simple_request(fd, 0, body, sizes[i], 1, &r);
            requests++;
            if (r.status != RESP_OK) {
                printf("# request %d (body of %zu bytes): %s\n", requests, sizes[i],
                       r.status == RESP_CLOSED ? "closed" : "timeout");
                failed = 1;
                break;
            }
            n = answer(&r);
            if (n != last + 1) {
                wrong++;
            }
            last++;
        }
    }
    CHECK(!failed, "%d requests on the same connection, none lost", requests);
    CHECK(wrong == 0, "the responses are in order (%d wrong)", wrong);
    CHECK(server_alive(&s), "the application is still running");
    close(fd);
    stop_server(&s);
    free(body);
}

static void test_params_limit(void)
{
    Server s;

    start_server(&s, "2000", 0);
    CHECK(s.pid != 0, "the application starts with FCGI_MAX_PARAMS_SIZE=2000: %s", s.error);
    if (s.pid == 0) {
        return;
    }
    CHECK(ask(&s, 0) == 1, "a small request is accepted");
    CHECK(ask(&s, 1500) == 2, "a request below the limit is accepted");
    CHECK(ask(&s, 3000) == -1, "a parameter over the limit is refused");
    CHECK(server_alive(&s), "the application is still running");
    CHECK(ask(&s, 3000) == -1, "and it refuses it again");
    CHECK(ask(&s, 0) >= 1, "a small request is accepted afterwards");

    CHECK(ask_evil(&s) == 0, "a parameter of about 2 GB is refused");
    CHECK(server_alive(&s), "the application is still running");
    CHECK(ask(&s, 0) >= 1, "and it answers the next request");
    stop_server(&s);

    /* Without a limit, a big request is accepted. */
    start_server(&s, NULL, 0);
    CHECK(s.pid != 0, "the application starts without limit: %s", s.error);
    if (s.pid != 0) {
        CHECK(ask(&s, 100000) == 1, "without limit, a parameter of 100000 bytes is accepted");
        stop_server(&s);
    }

    /* 0 means no limit. */
    start_server(&s, "0", 0);
    CHECK(s.pid != 0, "FCGI_MAX_PARAMS_SIZE=0 is accepted: %s", s.error);
    if (s.pid != 0) {
        CHECK(ask(&s, 5000) == 1, "0 means no limit");
        stop_server(&s);
    }
}

static void test_invalid_limit(void)
{
    static const char *const values[] = { "abc", "12x", "-5" };
    size_t i;

    for (i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        Server s;
        start_server(&s, values[i], 0);
        CHECK(s.pid == 0 && strstr(s.error, "FCGX_Init") != NULL,
              "FCGI_MAX_PARAMS_SIZE='%s' is an error of FCGX_Init (%s)", values[i],
              s.error[0] ? s.error : "it started");
        stop_server(&s);
    }
}

/*
 * No limit configured and no memory for what the request announces: this
 * used to abort the application (an assertion on the result of malloc).
 */
static void test_no_memory(void)
{
    Server s;

    start_server(&s, NULL, (rlim_t) 256 << 20);
    CHECK(s.pid != 0, "the application starts with a limited memory: %s", s.error);
    if (s.pid == 0) {
        return;
    }
    CHECK(ask(&s, 0) == 1, "a small request is accepted");
    CHECK(ask_evil(&s) == 0, "a parameter of about 2 GB is refused");
    CHECK(server_alive(&s), "the application did not abort");
    CHECK(ask(&s, 0) >= 1, "and it answers the next request");
    stop_server(&s);
}

/*
 * An address that starts with @ is an abstract socket address (Linux): the
 * socket has no file.  It works as the others, and it is not created in the
 * file system.
 */
static void test_abstract_address(void)
{
#ifdef __linux__
    Server s;
    char name[sizeof(s.path)];

    use_abstract_address = 1;
    start_server(&s, NULL, 0);
    use_abstract_address = 0;
    CHECK(s.pid != 0, "the application listens on an abstract address: %s", s.error);
    if (s.pid == 0) {
        return;
    }
    snprintf(name, sizeof(name), "%s", s.path);
    CHECK(ask(&s, 0) == 1, "a request is answered through the abstract address");
    CHECK(ask(&s, 100) == 2, "and another one");
    CHECK(access(name, F_OK) != 0 && access(name + 1, F_OK) != 0,
          "no file is created (%s)", name);
    stop_server(&s);
#else
    printf("# abstract addresses: Linux only, skipped\n");
#endif
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);

    test_unread_body();
    test_params_limit();
    test_invalid_limit();
    test_no_memory();
    test_abstract_address();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
