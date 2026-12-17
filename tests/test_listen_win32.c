/*
 * Windows: the interfaces a TCP listening socket is bound to.
 *
 *   "localhost:<port>"   the loopback interface only
 *   ":<port>", "*:<port>" all the interfaces
 *   any other host, or an invalid port: refused
 *
 * The sockets are opened with FCGX_OpenSocket() and the address they listen
 * on is read in the table of the TCP connections of the system.
 *
 * Build (from the root of the sources, after nmake -f Makefile.nt):
 *   cl /I include tests\test_listen_win32.c libfcgi\Release\libfcgi.lib ws2_32.lib iphlpapi.lib
 */

#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fcgiapp.h"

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

/*
 * The local address (host order) of the socket that listens on the port:
 * 0 if it listens on every interface, -1 if no socket listens on it.
 */
static long listening_address(unsigned port)
{
    DWORD size = 0, i;
    MIB_TCPTABLE *table;
    long found = -1;

    GetTcpTable(NULL, &size, FALSE);
    table = malloc(size);
    if (table == NULL || GetTcpTable(table, &size, FALSE) != NO_ERROR) {
        free(table);
        return -2;
    }
    for (i = 0; i < table->dwNumEntries; i++) {
        MIB_TCPROW *row = &table->table[i];
        if (row->dwState == MIB_TCP_STATE_LISTEN
            && ntohs((u_short) row->dwLocalPort) == port) {
            found = (long) ntohl(row->dwLocalAddr);
            break;
        }
    }
    free(table);
    return found;
}

static unsigned next_port;

/* Opens the socket; returns the address it listens on, see above. */
static long open_and_look(const char *format, int *fd)
{
    char spec[64];
    unsigned port = next_port++;

    sprintf(spec, format, port);
    *fd = FCGX_OpenSocket(spec, 5);
    if (*fd < 0) {
        return -3;
    }
    return listening_address(port);
}

#define LOOPBACK ((long) 0x7f000001)

static void test_hosts(void)
{
    int fd;
    long addr;

    addr = open_and_look("localhost:%u", &fd);
    CHECK(addr == LOOPBACK, "localhost listens on the loopback interface only (%ld)", addr);
    addr = open_and_look("LOCALHOST:%u", &fd);
    CHECK(addr == LOOPBACK, "the host name is not case sensitive (%ld)", addr);
    addr = open_and_look(":%u", &fd);
    CHECK(addr == 0, "no host: all the interfaces (%ld)", addr);
    addr = open_and_look("*:%u", &fd);
    CHECK(addr == 0, "*: all the interfaces (%ld)", addr);
}

static void test_big_ports(void)
{
    int fd;
    long addr;

    /* The dynamic ports, which are above 32767. */
    addr = open_and_look(":%u", &fd);
    CHECK(addr == 0 && next_port - 1 > 32767, "a port above 32767 (%u): %ld", next_port - 1, addr);
}

static void test_invalid(void)
{
    int fd;

    fd = FCGX_OpenSocket(":70000", 5);
    CHECK(fd < 0, "a port above 65535 is refused (%d)", fd);
    fd = FCGX_OpenSocket("localhost:123456", 5);
    CHECK(fd < 0, "a port with 6 digits is refused, not truncated (%d)", fd);
}

/* A host other than localhost: the library exits with a message. */
static void test_other_host(const char *self)
{
    intptr_t status = _spawnl(_P_WAIT, self, self, "--open", "example.com:49000", NULL);
    CHECK(status == 1, "another host name makes the application exit with 1 (%d)", (int) status);
    status = _spawnl(_P_WAIT, self, self, "--open", "localhostfoo:49000", NULL);
    CHECK(status == 1, "a host name that only starts with localhost is refused (%d)", (int) status);
}

int main(int argc, char **argv)
{
    if (FCGX_Init() != 0) {
        printf("FCGX_Init failed\n");
        return 99;
    }
    if (argc == 3 && strcmp(argv[1], "--open") == 0) {
        return FCGX_OpenSocket(argv[2], 5) < 0 ? 2 : 0;
    }

    next_port = 49152 + (unsigned) (_getpid() % 8000) * 2;
    test_hosts();
    test_big_ports();
    test_invalid();
    test_other_host(argv[0]);

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
