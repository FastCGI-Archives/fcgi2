/*
 * Tests of FCGX_FPrintF / FCGX_VFPrintF: the output must be the one of the
 * C library (snprintf) for every format the function supports, and the
 * formats it does not support must be reported with -1.
 *
 * The stream is written to one end of a socketpair, the other end is read
 * and the FastCGI records are decoded.
 */

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "fcgiapp.h"
#include "fastcgi.h"

static int checks, failures;
static FCGX_Stream *stream;
static int peer;

#define CHECK(cond, ...) do { \
    checks++; \
    if (!(cond)) { \
        failures++; \
        printf("not ok - line %d: ", __LINE__); \
        printf(__VA_ARGS__); \
        printf("\n"); \
    } \
} while (0)

/* Reads what the stream sent, and returns the content of the STDOUT records. */
static char *drain(size_t *len)
{
    static unsigned char buf[1 << 20];
    static char out[1 << 20];
    size_t have = 0, used = 0, n = 0;
    ssize_t r;

    FCGX_FFlush(stream);
    while ((r = recv(peer, buf + have, sizeof(buf) - have, MSG_DONTWAIT)) > 0) {
        have += (size_t) r;
    }
    while (used + 8 <= have) {
        size_t clen = (size_t) (buf[used + 4] << 8 | buf[used + 5]);
        size_t plen = buf[used + 6];
        if (used + 8 + clen + plen > have) {
            break;
        }
        if (buf[used + 1] == FCGI_STDOUT) {
            memcpy(out + n, buf + used + 8, clen);
            n += clen;
        }
        used += 8 + clen + plen;
    }
    out[n] = '\0';
    *len = n;
    return out;
}

/* The output of FCGX_VFPrintF must be the one of vsnprintf. */
static void check_format(int line, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void check_format(int line, const char *fmt, ...)
{
    static char expected[1 << 16];
    va_list ap, ap2;
    int n, want;
    size_t len;
    char *got;

    if (getenv("TEST_TRACE")) fprintf(stderr, "line %d: %s\n", line, fmt);
    va_start(ap, fmt);
    va_copy(ap2, ap);
    want = vsnprintf(expected, sizeof(expected), fmt, ap);
    va_end(ap);

    n = FCGX_VFPrintF(stream, fmt, ap2);
    va_end(ap2);
    got = drain(&len);

    checks++;
    if (n != want || len != (size_t) want || strcmp(got, expected) != 0) {
        failures++;
        printf("not ok - line %d: \"%s\": expected %d \"%.60s\", got %d \"%.60s\"\n",
               line, fmt, want, expected, n, got);
    }
}

#define F(...) check_format(__LINE__, __VA_ARGS__)

/* A format that is not supported: -1, and what precedes it is written. */
static void check_refused(int line, const char *expected_prefix, const char *fmt, ...)
{
    va_list ap;
    int n;
    size_t len;
    char *got;

    va_start(ap, fmt);
    n = FCGX_VFPrintF(stream, fmt, ap);
    va_end(ap);
    got = drain(&len);

    checks++;
    if (n != -1 || strcmp(got, expected_prefix) != 0) {
        failures++;
        printf("not ok - line %d: \"%s\": expected -1 and \"%s\", got %d and \"%s\"\n",
               line, fmt, expected_prefix, n, got);
    }
}

#define R(prefix, ...) check_refused(__LINE__, prefix, __VA_ARGS__)

static void test_integers(void)
{
    size_t z = 123456789u;
    ptrdiff_t t = -4242;
    intmax_t j = INTMAX_MIN;
    uintmax_t uj = UINTMAX_MAX;

    F("%d|%i|%u|%o|%x|%X", -42, 42, 4000000000u, 0777, 0xbeef, 0xBEEF);
    F("%ld|%lu|%lx", LONG_MIN, ULONG_MAX, 0xdeadbeefL);
    F("%lld|%llu|%llx", -9000000000000000000LL, 18000000000000000000ULL, 0x123456789abcdefLL);
    F("%hd|%hu|%hx", (short) -3, (unsigned short) 65535, (unsigned short) 0xabcd);
    F("%hhd|%hhu|%hhx|%hhi|%hho", (signed char) -5, (unsigned char) 250,
      (unsigned char) 0xab, (signed char) 7, (unsigned char) 8);
    F("%zu|%zd|%zx|%zX|%zo", z, (ssize_t) -77, z, z, z);
    F("%td|%tu|%tx|%ti", t, (ptrdiff_t) 99, (ptrdiff_t) 255, t);
    F("%jd|%ju|%jx|%jo", j, uj, uj, uj);
    F("%5d|%-5d|%05d|%+d|% d|%+5d|%-+5d", 42, 42, 42, 42, 42, 42, 42);
    F("%#x|%#X|%#o|%#10x|%-#10x|%#010x", 255, 255, 8, 255, 255, 255);
    F("%.5d|%8.5d|%-8.5d|%.0d|%.0d", 42, 42, 42, 0, 1);
    F("%*d|%-*d|%.*d|%*.*d", 6, 7, 6, 7, 4, 9, 8, 5, 3);
    F("%*d", -6, 7);
    F("%zu|%5zu|%-5zu|%05zu|%.8zu", z, (size_t) 3, (size_t) 3, (size_t) 3, (size_t) 3);
    F("%hhd|%5hhd|%-5hhu", (signed char) -1, (signed char) -1, (unsigned char) 200);
    F("%%|a%%b");
    F("%c|%5c|%-5c|", 'x', 'y', 'z');
}

static void test_floats(void)
{
    F("%f|%e|%E|%g|%G", 3.14159265, 3.14159265, 3.14159265, 3.14159265, 3.14159265e-10);
    F("%F|%.2F|%10.3F|%-10.1F|", 3.14159265, 3.14159265, 3.14159265, 3.14159265);
    F("%lf|%le|%lg|%lF|%lE|%lG", 1.5, 1.5, 1.5, 1.5, 1.5, 1.5);
    F("%Lf|%Le|%Lg|%LF|%LE|%LG", (long double) 2.25L, (long double) 2.25L,
      (long double) 2.25L, (long double) 2.25L, (long double) 2.25L,
      (long double) 2.25L);
    F("%a|%A|%.3a|%.0A|%10.2a", 1.0, 255.5, 3.14159265, 0.5, 1.0);
    F("%la|%lA", 1.5, 1.5);
    F("%La|%LA", (long double) 1.5L, (long double) 1.5L);
    F("%+f|% f|%08.3f|%-8.3f|%#.0f|%+e", 2.5, 2.5, -2.5, 2.5, 3.0, 2.5);
    F("%.0f|%.0f|%.0f", 0.5, 1.5, 2.5);
    F("%*.*f|%-*.*e", 12, 4, 3.14159265, 12, 2, 31415.9265);
    F("%f|%F|%e|%E|%g|%G", HUGE_VAL, HUGE_VAL, -HUGE_VAL, HUGE_VAL, -HUGE_VAL, HUGE_VAL);
    F("%f|%F|%a|%A", NAN, NAN, NAN, NAN);
    F("%f|%e|%g|%a", 0.0, -0.0, -0.0, -0.0);
    F("%f", 1e300);
    F("%.100f", 1.0 / 3.0);
    F("%.100F|%.60a", 1.0 / 3.0, 1.0 / 3.0);
    F("%.50Lf", (long double) 1.0L / 3.0L);
    F("%300.200f|%205.200f|%-300.200f", 2.0 / 3.0, 2.0 / 3.0, 2.0 / 3.0);
    F("%100.50e|%100.50g|%120.100a", 2.0 / 3.0, 2.0 / 3.0, 2.0 / 3.0);
    F("%g|%g|%g|%g", 100000.0, 1000000.0, 0.0001, 0.00001);
}

static void test_strings(void)
{
    char big[20001];
    const char *volatile none = NULL;   /* volatile: the compiler must not see the NULL */

    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';

    F("%s|%10s|%-10s|%.3s|%10.3s|%-10.3s|", "hello", "hello", "hello", "hello", "hello", "hello");
    F("%s|%.0s|%*s|%-*s|%.*s", "", "abc", 8, "abc", 8, "abc", 2, "abc");
    F("%s", none);
    F("%10s|%-10s|%.10s", none, none, none);
    F("no conversion at all");
    F("%s", big);
    F("%s|%s|%s", big, big, big);
    F("%s-%d-%s-%d", "a", 1, "b", 2);
    F("%p|%p", (void *) &checks, (void *) NULL);
    F("%20p|%-20p|", (void *) &checks, (void *) &checks);
}

static void test_count(void)
{
    int n = -1;
    short h = -1;
    long l = -1;
    size_t len;
    char *got;
    int r;

    r = FCGX_FPrintF(stream, "abc%ndef%hn%ln", &n, &h, &l);
    got = drain(&len);
    CHECK(r == 6 && strcmp(got, "abcdef") == 0, "%%n: returned %d, \"%s\"", r, got);
    CHECK(n == 3 && h == 6 && l == 6, "%%n counts: %d %d %ld", n, (int) h, l);
}

static void test_refused(void)
{
    R("abc", "abc%lcdef", L'x');
    R("abc", "abc%lsdef", L"x");
    R("", "%y");
    R("12", "%d%d%y%d", 1, 2, 3);
    R("x", "x%zn", (size_t *) NULL);
    R("x", "x%hhs", "a");
    R("x", "x%1000000000d", 5);
    R("x", "x%.1000000000f", 5.0);
}

static void test_return_value(void)
{
    size_t len;
    char *got;
    int r;

    r = FCGX_FPrintF(stream, "%d-%s", 12, "ab");
    got = drain(&len);
    CHECK(r == 5 && len == 5 && strcmp(got, "12-ab") == 0, "return value %d", r);

    r = FCGX_FPrintF(stream, "%s", "");
    got = drain(&len);
    CHECK(r == 0 && len == 0, "empty output returns %d", r);
}

int main(void)
{
    int fds[2];

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        perror("socketpair");
        return 99;
    }
    peer = fds[1];
    stream = FCGX_CreateWriter(fds[0], 1, 8192, FCGI_STDOUT);
    if (stream == NULL) {
        printf("FCGX_CreateWriter failed\n");
        return 99;
    }
    /* The socket buffer is smaller than the big strings: read it while
       writing is not possible in a single thread, so make it big. */
    {
        int size = 1 << 20;
        setsockopt(fds[0], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
        setsockopt(fds[1], SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
    }

    test_integers();
    test_floats();
    test_strings();
    test_count();
    test_refused();
    test_return_value();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
