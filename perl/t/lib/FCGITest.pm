package FCGITest;

# Helpers for the FCGI tests.  Only modules of the Perl core are used: there
# is a minimal FastCGI client (no FCGI::Client needed) and a way to run a
# FastCGI application, listening on a unix domain socket, in a child process.
#
# The parent process must never load FCGI itself: the library reads its
# configuration (the FCGI_* environment variables) when it is loaded, and
# a child process could not change it afterwards.

use strict;
use warnings;

use Config;
use Exporter 'import';
use File::Temp ();
use IO::Select;
use IO::Socket::UNIX;
use POSIX ();
use Socket qw(SOCK_STREAM);

our @EXPORT_OK = qw(
    skip_reason start_server stop_server is_running connect_client
    fcgi_request name_value
);

# The applications started by start_server().
my @SERVERS;

use constant {
    FCGI_BEGIN_REQUEST => 1,
    FCGI_END_REQUEST   => 3,
    FCGI_PARAMS        => 4,
    FCGI_STDIN         => 5,
    FCGI_STDOUT        => 6,
    FCGI_STDERR        => 7,
};

# Returns the reason why these tests cannot run here, or undef.
sub skip_reason {
    return 'no fork' unless $Config{d_fork};
    return 'UNIX domain sockets are not available on this platform'
        if $^O =~ m/^(?:MSWin32|NetWare|os2|qnx|nto|vos)$/;
    return;
}

# A FastCGI record.
sub record {
    my ($type, $id, $body) = @_;
    return pack('CCnnCx', 1, $type, $id, length $body, 0) . $body;
}

# A name-value pair, as sent in the FCGI_PARAMS stream.
sub name_value {
    my ($name, $value) = @_;
    my $len = sub { $_[0] < 128 ? pack('C', $_[0]) : pack('N', $_[0] | 0x80000000) };
    return $len->(length $name) . $len->(length $value) . $name . $value;
}

# Splits data in records of at most $max bytes, followed by an empty one.
sub stream {
    my ($type, $id, $data, $max) = @_;
    my $out = '';
    for (my $pos = 0; $pos < length $data; $pos += $max) {
        $out .= record($type, $id, substr($data, $pos, $max));
    }
    return $out . record($type, $id, '');
}

# Starts a FastCGI application in a child process.
#
#   handler => sub { ... }   called for each request, with STDIN, STDOUT,
#                            STDERR and %ENV bound to the request
#   main    => sub { ... }   alternatively, replaces the whole accept loop;
#                            gets the path of the socket and the socket
#   env     => { ... }       environment variables set before FCGI is loaded
#
# Returns a hash reference with the keys pid, path and, if FCGI could not be
# loaded, error.
sub start_server {
    my (%opt) = @_;

    my $dir = File::Temp::tempdir(CLEANUP => 1);
    my $path = "$dir/fcgi.sock";

    pipe(my $reader, my $writer) or die "pipe: $!";
    my $pid = fork;
    die "fork: $!" unless defined $pid;

    if (!$pid) {
        close $reader;
        $writer->autoflush(1);
        # Never outlive the test, whatever happens: a running child would
        # keep the test harness waiting.
        alarm(120);
        $ENV{$_} = $opt{env}{$_} for keys %{ $opt{env} || {} };

        if (!eval { require FCGI; 1 }) {
            print {$writer} "ERROR: $@";
            POSIX::_exit(3);
        }

        my $socket = FCGI::OpenSocket($path, 5);
        print {$writer} "READY\n";
        close $writer;

        if ($opt{main}) {
            $opt{main}->($path, $socket);
        }
        else {
            my $request = FCGI::Request(\*STDIN, \*STDOUT, \*STDERR,
                                        \%ENV, $socket);
            while ($request->Accept() >= 0) {
                $opt{handler}->();
            }
        }
        POSIX::_exit(0);
    }

    close $writer;
    my $select = IO::Select->new($reader);
    my $answer = '';
    if ($select->can_read(15)) {
        local $/;
        $answer = <$reader>;
    }
    close $reader;

    my $server = { pid => $pid, path => $path, owner => $$ };
    if ($answer =~ /^ERROR: (.*)/s) {
        $server->{error} = $1;
        waitpid $pid, 0;
        $server->{pid} = undef;
    }
    elsif ($answer !~ /^READY/) {
        kill 'KILL', $pid;
        waitpid $pid, 0;
        die "the FastCGI application did not start: '$answer'";
    }
    else {
        push @SERVERS, $server;
    }
    return $server;
}

# Stop the applications that are still running when the test ends, also
# when it fails.
END {
    for my $server (@SERVERS) {
        next unless $server->{pid} && $server->{owner} == $$;
        kill 'KILL', $server->{pid};
        waitpid $server->{pid}, 0;
    }
}

# Stops the child process and returns its wait status.
sub stop_server {
    my ($server) = @_;
    return unless $server->{pid};
    my $pid = $server->{pid};
    kill 'TERM', $pid;
    my $done = 0;
    for (1 .. 30) {
        $done = waitpid($pid, POSIX::WNOHANG());
        last if $done;
        select undef, undef, undef, 0.1;
    }
    if (!$done) {
        kill 'KILL', $pid;
        waitpid $pid, 0;
    }
    my $status = $?;
    $server->{pid} = undef;
    return $status;
}

# Whether the application is still running.
sub is_running {
    my ($server) = @_;
    return $server->{pid} && waitpid($server->{pid}, POSIX::WNOHANG()) == 0;
}

sub connect_client {
    my ($server) = @_;
    my $client;
    for (1 .. 50) {
        $client = IO::Socket::UNIX->new(Peer => $server->{path},
                                        Type => SOCK_STREAM);
        last if $client;
        select undef, undef, undef, 0.1;
    }
    $client or die "cannot connect to $server->{path}: $!";
    return $client;
}

# Sends a request and reads the response.
#
#   params     => { NAME => value, ... }   the CGI environment
#   raw_params => '...'                    the FCGI_PARAMS stream, as is
#   stdin      => '...'                    the body of the request
#   keep       => 1                        keep the connection open
#   timeout    => seconds to wait for the response (5)
#   chunk      => size of the FCGI_STDIN records (8000)
#
# Returns { ok => 1, stdout => ..., stderr => ... } or { ok => 0, error => ... }
# where error is 'closed' (the application closed the connection),
# 'timeout' or 'write'.
sub fcgi_request {
    my ($client, %opt) = @_;
    my $id = 1;

    my $params = defined $opt{raw_params}
        ? $opt{raw_params}
        : join '', map { name_value($_, $opt{params}{$_}) }
                   sort keys %{ $opt{params} || {} };
    my $request =
        record(FCGI_BEGIN_REQUEST, $id,
               pack('nCx5', 1, $opt{keep} ? 1 : 0))
        . stream(FCGI_PARAMS, $id, $params, 65535)
        . stream(FCGI_STDIN, $id, defined $opt{stdin} ? $opt{stdin} : '',
                 $opt{chunk} || 8000);

    local $SIG{PIPE} = 'IGNORE';
    my $pos = 0;
    while ($pos < length $request) {
        my $n = syswrite($client, $request, 65536, $pos);
        return { ok => 0, error => 'write' } unless defined $n;
        $pos += $n;
    }

    my $select = IO::Select->new($client);
    my $timeout = $opt{timeout} || 5;
    my %out = (stdout => '', stderr => '');
    my $buffer = '';
    for (;;) {
        while (length $buffer >= 8) {
            my ($version, $type, $rid, $len, $pad) = unpack 'CCnnC', $buffer;
            last if length $buffer < 8 + $len + $pad;
            my $body = substr $buffer, 8, $len;
            substr($buffer, 0, 8 + $len + $pad) = '';
            if    ($type == FCGI_STDOUT) { $out{stdout} .= $body }
            elsif ($type == FCGI_STDERR) { $out{stderr} .= $body }
            elsif ($type == FCGI_END_REQUEST) {
                return { ok => 1, %out };
            }
        }
        return { ok => 0, error => 'timeout' } unless $select->can_read($timeout);
        my $n = sysread($client, $buffer, 65536, length $buffer);
        return { ok => 0, error => 'closed' } unless $n;
    }
}

1;
