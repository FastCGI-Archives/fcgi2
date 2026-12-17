use strict;
use warnings;

use FindBin;
use lib "$FindBin::Bin/lib";

use FCGITest qw(skip_reason start_server stop_server is_running connect_client fcgi_request);
use POSIX ();
use Symbol ();
use Test::More;

if (my $reason = skip_reason()) {
    plan skip_all => $reason;
}

# 1. read() with an offset: a huge offset used to make Perl die with
#    "Out of memory!", which cannot be caught.
my $server = start_server(handler => sub {
    my $mode = $ENV{MODE};
    my $buffer = 'abc';
    my ($result, $error);
    if ($mode eq 'append') {
        $result = read(STDIN, $buffer, 3, 3);
    }
    elsif ($mode eq 'pad') {
        $result = read(STDIN, $buffer, 3, 6);
    }
    elsif ($mode eq 'negative') {
        $result = read(STDIN, $buffer, 3, -1);
    }
    elsif ($mode eq 'too negative') {
        $result = eval { read(STDIN, $buffer, 3, -10) };
        ($error = $@) =~ s/ at .*//s;
    }
    elsif ($mode eq 'huge') {
        $result = eval { read(STDIN, $buffer, 10, 2147483647) };
        ($error = $@) =~ s/ at .*//s;
    }
    elsif ($mode eq 'huge length') {
        $result = eval { read(STDIN, $buffer, 2147483647, 1) };
        ($error = $@) =~ s/ at .*//s;
    }
    print "Content-Type: text/plain\r\n\r\n",
          "result=", (defined $result ? $result : 'undef'),
          " buffer=", join('', map { /[ -~]/ ? $_ : sprintf('\\x%02x', ord) } split //, $buffer),
          " error=", ($error // ''), "\n";
});
ok(!$server->{error}, 'the application starts') or BAIL_OUT($server->{error});

sub run_mode {
    my ($mode) = @_;
    my $r = fcgi_request(connect_client($server), stdin => 'XYZ',
                         params => { REQUEST_METHOD => 'POST', MODE => $mode });
    return $r->{ok} ? $r->{stdout} =~ /\r\n\r\n(.*)\n\z/s ? $1 : 'bad response' : $r->{error};
}

is(run_mode('append'), 'result=3 buffer=abcXYZ error=', 'read() with an offset at the end');
is(run_mode('pad'), 'result=3 buffer=abc\x00\x00\x00XYZ error=',
   'read() with an offset past the end pads with zeros');
is(run_mode('negative'), 'result=3 buffer=abXYZ error=', 'read() with a negative offset');
like(run_mode('too negative'), qr/^result=undef buffer=abc error=Offset outside string$/,
     'read() with a negative offset outside the string');
like(run_mode('huge'), qr/^result=undef buffer=abc error=Offset outside string$/,
     'read() with a huge offset is an error that can be caught');
like(run_mode('huge length'), qr/^result=undef buffer=abc error=Offset outside string$/,
     'read() with a huge length and an offset is an error that can be caught');
ok(is_running($server), 'the application is still running');
stop_server($server);

# 2. A request that is destroyed while it is accepted and bound to the file
#    handles.  The globs may have no other reference: they used to be freed
#    before the request was finished, and used afterwards (a crash).
#    Note that using freed memory only crashes sometimes: this test reliably
#    fails on the old code only under a memory checker (valgrind, or
#    AddressSanitizer with the module built with -fsanitize=address).
$server = start_server(main => sub {
    my ($path, $socket) = @_;
    {
        my $request = FCGI::Request(Symbol::gensym(), Symbol::gensym(),
                                    Symbol::gensym(), {}, $socket);
        $request->Accept() >= 0 or POSIX::_exit(2);
    }
    # Reached only if destroying the request did not crash.
    POSIX::_exit(0);
});
ok(!$server->{error}, 'a second application starts') or BAIL_OUT($server->{error});
# The request is never answered: do not wait for a response.
fcgi_request(connect_client($server), params => { REQUEST_METHOD => 'GET' },
             timeout => 1);
my $pid = $server->{pid};
my $done;
for (1 .. 100) {
    $done = waitpid($pid, POSIX::WNOHANG());
    last if $done;
    select undef, undef, undef, 0.1;
}
$server->{pid} = undef;
if (!$done) {
    kill 'KILL', $pid;
    waitpid $pid, 0;
    fail('the application ended');
}
else {
    is($? >> 8, 0, 'destroying an accepted request does not crash')
        or diag($? & 127 ? 'killed by signal ' . ($? & 127) : "exit status $?");
}

done_testing;
