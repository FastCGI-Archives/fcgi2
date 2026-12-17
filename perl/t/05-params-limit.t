use strict;
use warnings;

# The size of the parameters of a request can be limited with the
# FCGI_MAX_PARAMS_SIZE environment variable.  A request that is too big is
# refused, without allocating the memory it asks for, and the application
# goes on serving the other requests.

use FindBin;
use lib "$FindBin::Bin/lib";

use FCGITest qw(skip_reason start_server stop_server is_running connect_client
                fcgi_request name_value);
use Test::More;

if (my $reason = skip_reason()) {
    plan skip_all => $reason;
}

my $count = 0;
my $handler = sub {
    print "Content-Type: text/plain\r\n\r\n", ++$count, "\n";
};

# 1. With a limit.
my $server = start_server(handler => $handler, env => { FCGI_MAX_PARAMS_SIZE => 2000 });
ok(!$server->{error}, 'the application starts with FCGI_MAX_PARAMS_SIZE=2000')
    or BAIL_OUT($server->{error});

sub answered {
    my ($params) = @_;
    my $r = fcgi_request(connect_client($server), params => $params, timeout => 5);
    return $r->{ok};
}

ok(answered({ REQUEST_METHOD => 'GET' }), 'a small request is accepted');
ok(answered({ REQUEST_METHOD => 'GET', DATA => 'x' x 1500 }),
   'a request below the limit is accepted');
ok(!answered({ REQUEST_METHOD => 'GET', DATA => 'x' x 3000 }),
   'a parameter over the limit is refused');
ok(is_running($server), 'the application is still running');
ok(!answered({ REQUEST_METHOD => 'GET', map { ("PARAM_$_" => 'v' x 40) } 1 .. 100 }),
   'many parameters, over the limit together, are refused');
ok(answered({ REQUEST_METHOD => 'GET' }), 'a small request is accepted afterwards');

# A parameter that announces about 2 GB.  Nothing must be allocated for it:
# the application must neither die nor wait for the data.
{
    my $evil = pack('CN', 1, 0x7ffffff0 | 0x80000000) . 'A';
    my $r = fcgi_request(connect_client($server), raw_params => $evil);
    ok(!$r->{ok}, 'a parameter of about 2 GB is refused');
    ok(is_running($server), 'the application is still running');
    ok(answered({ REQUEST_METHOD => 'GET' }), 'and it answers the next request');
}
stop_server($server);

# 2. Without a limit, a big request is accepted.
$count = 0;
$server = start_server(handler => $handler);
ok(!$server->{error}, 'the application starts without limit') or BAIL_OUT($server->{error});
ok(answered({ REQUEST_METHOD => 'GET', DATA => 'x' x 100_000 }),
   'without limit, a parameter of 100000 bytes is accepted');
stop_server($server);

# 3. An invalid limit is an error, not a limit that is silently not applied.
for my $value ('abc', '12x', '-5') {
    my $s = start_server(handler => $handler, env => { FCGI_MAX_PARAMS_SIZE => $value });
    like($s->{error} || '', qr/FCGI_MAX_PARAMS_SIZE/,
         "FCGI_MAX_PARAMS_SIZE='$value': FCGI cannot be loaded");
    stop_server($s);    # only if it did start, which is a failure
}

# A limit of 0 means no limit.
$server = start_server(handler => $handler, env => { FCGI_MAX_PARAMS_SIZE => 0 });
ok(!$server->{error}, 'FCGI_MAX_PARAMS_SIZE=0 is accepted');
ok(answered({ REQUEST_METHOD => 'GET', DATA => 'x' x 5000 }), '0 means no limit');
stop_server($server);

done_testing;
