--TEST--
connections: socket connects by target, with status, persistence and time
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.entrypoint_callers=
php_prometheus.listen=127.0.0.1:19842
--FILE--
<?php
require __DIR__ . '/pp.inc';
$srv = stream_socket_server('tcp://127.0.0.1:19843');
$a = stream_socket_client('tcp://127.0.0.1:19843');
$b = stream_socket_client('tcp://LocalHost:19843', $e, $s, 1, STREAM_CLIENT_CONNECT | STREAM_CLIENT_PERSISTENT);
$c = fsockopen('127.0.0.1', 19843);
/* nothing listens on port 1 */
$bad = @stream_socket_client('tcp://127.0.0.1:1', $e, $s, 1);
$sock = sys_get_temp_dir() . '/pp-042-' . getmypid() . '.sock';
$u = stream_socket_server("unix://$sock");
$uc = stream_socket_client("unix://$sock");
$m = pp_scrape(19842);
$o = function ($t, $p, $st = 'ok') use ($m) {
    return pp_value($m, "php_connections_opened_total{type=\"socket\",target=\"$t\",persistent=\"$p\",status=\"$st\"}");
};
var_dump($o('127.0.0.1:19843', 'false'), $o('localhost:19843', 'true'), $o('127.0.0.1:1', 'false', 'error'));
var_dump($o("unix:$sock", 'false'));
var_dump((float) pp_value($m, 'php_connection_connect_seconds_total{type="socket",target="127.0.0.1:19843"}') > 0);
var_dump(pp_value($m, 'php_prometheus_targets_tracked'), pp_value($m, 'php_prometheus_max_targets'));
@unlink($sock);
?>
--EXPECT--
string(1) "2"
string(1) "1"
string(1) "1"
string(1) "1"
bool(true)
string(1) "4"
string(3) "256"
