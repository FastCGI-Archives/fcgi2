use strict;
use warnings;

# When the application does not read the whole body of a request, the rest
# of it must not be taken for the beginning of the next request on the same
# (persistent) connection.

use FindBin;
use lib "$FindBin::Bin/lib";

use FCGITest qw(skip_reason start_server stop_server is_running connect_client fcgi_request);
use Test::More;

if (my $reason = skip_reason()) {
    plan skip_all => $reason;
}

# An application that never reads its input.
my $count = 0;
my $server = start_server(handler => sub {
    print "Content-Type: text/plain\r\n\r\n", ++$count, "\n";
});
ok(!$server->{error}, 'the application starts') or BAIL_OUT($server->{error});

my $client = connect_client($server);

# Some bodies are bigger than the buffers, so that the data is still on the
# connection when the response is sent and the client sends the next
# request immediately.  It used to lose that request, from time to time:
# the loop is meant to make that likely.
my @sizes = (40_000, 100, 7, 0, 200_000, 5, 1, 300_000, 2);
my ($requests, $failed, $wrong) = (0, 0, 0);
my $last = 0;
ROUND: for my $round (1 .. 8) {
    for my $size (@sizes) {
        my $r = fcgi_request($client, keep => 1, stdin => 'x' x $size,
                             params => { REQUEST_METHOD => 'POST' });
        $requests++;
        if (!$r->{ok}) {
            $failed = "request $requests (body of $size bytes): $r->{error}";
            last ROUND;
        }
        $wrong++ unless $r->{stdout} =~ /\r\n\r\n(\d+)\n\z/ && $1 == $last + 1;
        $last++;
    }
}
ok(!$failed, "$requests requests on the same connection, none lost")
    or diag($failed);
is($wrong, 0, 'the responses are in order');
ok(is_running($server), 'the application is still running');

# An application that reads only a part of the body.
stop_server($server);
$count = 0;
$server = start_server(handler => sub {
    read(STDIN, my $buffer, 10);
    print "Content-Type: text/plain\r\n\r\n", ++$count, " ", length($buffer), "\n";
});
$client = connect_client($server);
my @answers;
for my $size (50_000, 3, 120_000, 20) {
    my $r = fcgi_request($client, keep => 1, stdin => 'y' x $size,
                         params => { REQUEST_METHOD => 'POST' });
    push @answers, $r->{ok} ? ($r->{stdout} =~ /\r\n\r\n(.*)\n\z/)[0] : $r->{error};
}
is_deeply(\@answers, ['1 10', '2 3', '3 10', '4 10'],
          'a partly read body is handled the same way');

# A connection that is not kept open is closed by the application.  (The
# application serves one connection at a time: close the previous one.)
close $client;
my $r = fcgi_request(connect_client($server), stdin => 'z' x 1000,
                     params => { REQUEST_METHOD => 'POST' });
ok($r->{ok}, 'a request without FCGI_KEEP_CONN is answered');

stop_server($server);
done_testing;
