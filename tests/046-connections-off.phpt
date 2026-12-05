--TEST--
connections=0: no connection series, no target slots
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19850
php_prometheus.connections=0
--FILE--
<?php
require __DIR__ . '/pp.inc';
$srv = stream_socket_server('tcp://127.0.0.1:19851');
$a = stream_socket_client('tcp://127.0.0.1:19851');
$m = pp_scrape(19850);
var_dump(strpos($m, 'php_connection'), strpos($m, 'php_http_'), strpos($m, 'targets'));
?>
--EXPECT--
bool(false)
bool(false)
bool(false)
