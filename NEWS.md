# Release notes

## 2.4.11

### Fixes

- The compiler warnings of GCC and MSVC are fixed (a pointer was truncated to
  32 bits on Win64 in an alignment helper; no change of behaviour).

### Releases

- The Java classes (`java/`, package `com.fastcgi`) are now compiled by the CI,
  and published as `fcgi-<version>.jar` (Java 8 bytecode) with each release.

## 2.4.10

### Changes in behaviour

Please read these before upgrading.

- **Windows: the host of a TCP listening address is now honoured (#79).**
  `localhost:<port>` used to listen on *all* the interfaces, so a service that
  was meant to be local was reachable from the network. It now listens on the
  loopback interface only. To listen on all the interfaces, use `:<port>` or
  `*:<port>` (the latter is new on Windows, it was already accepted on Unix).
  The host name must be exactly `localhost` (`localhostfoo:80` was accepted),
  and any other host is still refused. A port above 65535 is now an error
  instead of being truncated.
- **Linux: abstract socket addresses (#28).** A listening path that starts with
  `@` (for example `@mysocket`) is now an abstract socket address: the socket
  has no file. A relative path that already started with `@` is no longer a
  file: write `./@name` for it. On other systems, such a path is refused with
  an error message. There are no file permissions on an abstract socket: any
  process of the machine can connect to it.

### Fixes

- The build no longer needs an `m4` directory, and no longer prints warnings
  about obsolete macros (#78).

### Releases

- The notes of each release are taken from this file.

## 2.4.9

### Changes in behaviour

Please read these before upgrading.

- **The size of the parameters can be limited (#58).** The new
  `FCGI_MAX_PARAMS_SIZE` environment variable limits the total size of the
  parameters of a request, in bytes (0 or unset: no limit). A request over the
  limit is refused. A value that is not a number
  makes `FCGX_Init()` fail with `EINVAL`.
- **The unread body of a request is discarded (#65).** When an application does
  not read the whole body of a request, `FCGX_Finish_r()` now discards the rest
  instead of leaving it on a persistent connection, where it was taken for the
  beginning of the next request.
- **No more abort on an allocation failure (#58).** libfcgi used to abort on an
  assertion when `malloc()` failed, for example when a request announced a
  parameter of about 2 GB. The request is now refused and the application goes
  on.

### Fixes

- `cgi-fcgi -start` no longer kills the applications it has started (#81).
- 64-bit Windows: the pointers and handles of `os_win32.c` are no longer
  truncated to 32 bits, which made `FCGI_WEB_SERVER_ADDRS` unusable (#72, #79).
- `FCGX_FPrintF` and `FCGI_printf` support the C99 length modifiers (`hh`, `z`,
  `j`, `t`), `%F`, `%a`, `%A` and `%lf`, and print `(null)` for a null `%s`
  (#64). A width not smaller than the output no longer overflows the buffer.
- `FCGI_fwrite` takes a `const void *`, like `fwrite` (#27).
- `make dist` works again.

### Perl module (FCGI 0.83)

- Fixes of the XS code: a use after free when a request is destroyed, the
  offset of `read()`, and a failure of the initialization of the library, which
  now makes loading the module die.
- See `perl/ChangeLog`.

### Tests and releases

- `make check` runs tests of the library (formats of `FCGX_FPrintF`, the
  requests, the limit of the parameters, abstract addresses), and the Windows
  job of the CI tests the addresses of the listening sockets.
- The binaries (Linux, Windows x86 and x64) and the sources are published with
  each release.
