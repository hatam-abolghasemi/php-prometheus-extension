--TEST--
Idle targets are recycled when max_targets is over 90% full: a new host gets its own series again, never more than max_targets, and an open connection keeps its target
--SKIPIF--
<?php if (!function_exists('curl_init')) die('skip curl'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.connections=1
php_prometheus.connection_lifetime=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19938
php_prometheus.max_targets=16
php_prometheus.slot_idle_expiry=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
function transfer($port) { $c = curl_init("http://127.0.0.1:$port/healthz"); curl_setopt($c, CURLOPT_RETURNTRANSFER, true); curl_exec($c); }
function own($m) { return strpos($m, 'php_connections_opened_total{type="http",target="http://127.0.0.1:19938"') !== false; }
function tracked($m) { return (int) pp_value($m, 'php_prometheus_targets_tracked'); }
pp_wait_listen(19938);
$open = stream_socket_client('tcp://127.0.0.1:19938'); /* stays open and idle */
for ($i = 1; $i <= 20; $i++) {
    transfer($i); /* nothing listens there */
}
transfer(19938);
$m = pp_scrape(19938);
echo "full: "; var_dump(tracked($m), own($m), (int) pp_value($m, 'php_prometheus_targets_overflow_total') > 0);
for ($i = 0; $i < 3; $i++) {
    usleep(1200000);
    $m = pp_scrape(19938);
}
transfer(19938);
$m = pp_scrape(19938);
echo "recycled: "; var_dump(tracked($m) <= 16, own($m));
var_dump(strpos($m, 'php_connections_opened_total{type="socket",target="127.0.0.1:19938"') !== false);
?>
--EXPECT--
full: int(16)
bool(false)
bool(true)
recycled: bool(true)
bool(true)
bool(true)
