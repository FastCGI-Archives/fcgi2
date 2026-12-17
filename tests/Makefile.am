# Tests of the library, run by "make check".

AM_CPPFLAGS = -I$(top_srcdir)/include
LDADD = $(top_builddir)/libfcgi/libfcgi.la

if HAVE_UNIX_TESTS
check_PROGRAMS = test_printf test_requests
TESTS = $(check_PROGRAMS)

test_printf_SOURCES = test_printf.c
test_requests_SOURCES = test_requests.c
test_printf_LDADD = $(LDADD) -lm
endif

EXTRA_DIST = test_printf.c test_requests.c test_listen_win32.c
