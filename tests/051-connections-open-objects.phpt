--TEST--
connection_lifetime: a connection held by an object is open while the object lives; an explicit close frees it at once
--SKIPIF--
<?php if (!function_exists('socket_create') || PHP_VERSION_ID < 80000) die('skip sockets (Socket objects, PHP 8)'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19856
php_prometheus.connection_lifetime=1
php_prometheus.flush_interval=0
--FILE--
<?php
require __DIR__ . '/pp.inc';
function tick() { static $n = 0; return ++$n; }
$srv = stream_socket_server('tcp://127.0.0.1:19857');
$open = function () {
    $m = pp_scrape(19856);
    return (int) pp_value($m, 'php_connections_open{type="socket",target="127.0.0.1:19857"');
};
$s = socket_create(AF_INET, SOCK_STREAM, SOL_TCP);
socket_connect($s, '127.0.0.1', 19857);
var_dump($open());
socket_close($s);                 /* the object lives on, closed: freed at once */
var_dump($open());

$s = socket_create(AF_INET, SOCK_STREAM, SOL_TCP);
socket_connect($s, '127.0.0.1', 19857);
var_dump($open());
$s = null;                        /* the object is gone: freed at the next check */
usleep(1100000);
tick();
var_dump($open());
?>
--EXPECT--
int(1)
int(0)
int(1)
int(0)
