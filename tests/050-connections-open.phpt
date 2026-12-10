--TEST--
connection_lifetime: open connections and the oldest one's age; a closed handle, a finished child and a killed child free theirs
--SKIPIF--
<?php if (!function_exists('pcntl_fork') || !function_exists('posix_kill')) die('skip pcntl and posix'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19854
php_prometheus.connection_lifetime=1
php_prometheus.flush_interval=0
--FILE--
<?php
require __DIR__ . '/pp.inc';
function tick() { static $n = 0; return ++$n; }
$srv = stream_socket_server('tcp://127.0.0.1:19889');
$open = function () {
    $m = pp_scrape(19854);
    return (int) pp_value($m, 'php_connections_open{type="socket",target="127.0.0.1:19889",persistent="false"}');
};

$a = stream_socket_client('tcp://127.0.0.1:19889');
$b = fsockopen('127.0.0.1', 19889);
usleep(20000);
$m = pp_scrape(19854);
var_dump($open());
var_dump((float) pp_value($m, 'php_connection_age_seconds_max{type="socket",target="127.0.0.1:19889",persistent="false"}') >= 0.02);

/* closed: freed at the next check, once a second on a timed call's end */
fclose($a);
usleep(1100000);
tick();
var_dump($open());

/* a child's connections are freed when its request ends */
$pid = pcntl_fork();
if ($pid === 0) {
    $c = stream_socket_client('tcp://127.0.0.1:19889');
    exit(0);
}
pcntl_waitpid($pid, $status);
var_dump($open());

/* a killed child's, by the listener at the next scrape */
$pair = stream_socket_pair(STREAM_PF_UNIX, STREAM_SOCK_STREAM, STREAM_IPPROTO_IP);
$pid = pcntl_fork();
if ($pid === 0) {
    $c = stream_socket_client('tcp://127.0.0.1:19889');
    fwrite($pair[1], 'x');
    sleep(10);
    exit(0);
}
fread($pair[0], 1);
var_dump($open());
posix_kill($pid, SIGKILL);
pcntl_waitpid($pid, $status);
$open();                                  /* this scrape frees it */
var_dump($open());
?>
--EXPECT--
int(2)
bool(true)
int(1)
int(1)
int(2)
int(1)
