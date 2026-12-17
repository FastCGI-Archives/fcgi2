use strict;
use warnings;

use FindBin;
use lib "$FindBin::Bin/lib";

use FCGITest qw(skip_reason start_server stop_server connect_client fcgi_request);
use Test::More;

if (my $reason = skip_reason()) {
    plan skip_all => $reason;
}

# A FastCGI application that reads the whole body of the request.
my $count = 0;
my $server = start_server(handler => sub {
    local $/;
    my $body = <STDIN>;
    $body = '' unless defined $body;
    print STDERR "an error message\n" if $ENV{WANT_STDERR};
    print "Content-Type: text/plain\r\n\r\n",
          "n=", ++$count, " method=$ENV{REQUEST_METHOD}",
          " name=", ($ENV{SERVER_NAME} // 'undef'),
          " length=", length($body),
          " sum=", unpack('%32C*', $body), "\n";
});

ok(!$server->{error}, 'the application starts') or BAIL_OUT($server->{error});

my $client = connect_client($server);

# A simple request.
my $r = fcgi_request($client, keep => 1, params => {
    REQUEST_METHOD => 'GET', SERVER_NAME => 'example.org',
});
ok($r->{ok}, 'GET: a response is received');
like($r->{stdout}, qr/\AContent-Type: text\/plain\r\n\r\nn=\d+ method=GET name=example\.org length=0 /,
     'GET: the environment is passed to the application');

# Several requests on the same connection.
my @n;
for my $i (1 .. 5) {
    $r = fcgi_request($client, keep => 1, params => { REQUEST_METHOD => 'GET' });
    push @n, $r->{ok} && $r->{stdout} =~ /n=(\d+)/ ? $1 : undef;
}
is_deeply(\@n, [ map { $n[0] + $_ } 0 .. 4 ], 'five requests on the same connection');

# A body that spans several FCGI_STDIN records.
my $body = join '', map { chr($_ % 256) } 1 .. 100_000;
$r = fcgi_request($client, keep => 1, stdin => $body,
                  params => { REQUEST_METHOD => 'POST' });
ok($r->{ok}, 'POST: a response is received');
is((($r->{stdout} || '') =~ /length=(\d+) sum=(\d+)/)[0], 100_000,
   'POST: the whole body is read');
is((($r->{stdout} || '') =~ /length=(\d+) sum=(\d+)/)[1],
   unpack('%32C*', $body), 'POST: the body is not altered');

# A big parameter, which spans two FCGI_PARAMS records.
$r = fcgi_request($client, keep => 1, params => {
    REQUEST_METHOD => 'GET', SERVER_NAME => 'x' x 70_000,
});
ok($r->{ok}, 'a 70000 byte parameter: a response is received');
like($r->{stdout} || '', qr/ name=x{70000} /, 'a 70000 byte parameter is received intact');

# Many parameters (the list of parameters grows several times).
$r = fcgi_request($client, keep => 1, params => {
    REQUEST_METHOD => 'GET',
    map { ("PARAM_$_" => "value $_") } 1 .. 300,
});
ok($r->{ok}, '300 parameters: a response is received');

# The standard error stream.
$r = fcgi_request($client, params => { REQUEST_METHOD => 'GET', WANT_STDERR => 1 });
is($r->{stderr}, "an error message\n", 'the standard error stream is received');

stop_server($server);
done_testing;
