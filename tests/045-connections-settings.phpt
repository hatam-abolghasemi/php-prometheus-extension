--TEST--
connections: connection_targets, max_targets overflow, histogram
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.entrypoint_callers=
php_prometheus.listen=127.0.0.1:19847
php_prometheus.connection_targets=127.0.0.1:298*, unix:*
php_prometheus.max_targets=16
php_prometheus.connection_histogram=1
php_prometheus.buckets=0.5
--FILE--
<?php
require __DIR__ . '/pp.inc';
$srv = stream_socket_server('tcp://127.0.0.1:29848');
for ($p = 29849; $p < 29870; $p++) {
    /* refused, but each one a target */
    @stream_socket_client("tcp://127.0.0.1:$p", $e, $s, 1);
}
$a = stream_socket_client('tcp://127.0.0.1:29848');
/* outside connection_targets */
$b = stream_socket_client('tcp://localhost:29848');
$m = pp_scrape(19847);
var_dump(pp_value($m, 'php_prometheus_targets_tracked'), pp_value($m, 'php_prometheus_targets_overflow_total'));
/* ports no other test listens on (they run in parallel); 6 of the 22 targets over max_targets (5 refused ports, 127.0.0.1:29848), and
 * localhost outside the allowlist, under target="other" */
var_dump(pp_value($m, 'php_connections_opened_total{type="socket",target="other",persistent="false",status="error"}'),
    pp_value($m, 'php_connections_opened_total{type="socket",target="other",persistent="false",status="ok"}'));
var_dump(pp_value($m, 'php_connection_connect_seconds_histogram_count{type="socket",target="other",persistent="false"}'));
var_dump(pp_value($m, 'php_connection_connect_seconds_histogram_bucket{type="socket",target="other",persistent="false",le="0.5"}'));
var_dump(pp_value($m, 'php_connection_connect_seconds{type="socket",target="other"}'));
?>
--EXPECT--
string(2) "16"
string(1) "6"
string(1) "5"
string(1) "2"
string(1) "7"
string(1) "7"
NULL
