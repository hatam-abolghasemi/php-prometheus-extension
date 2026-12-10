--TEST--
Type: worker turns function series on; an invalid type warns and changes nothing
--INI--
php_prometheus.enable=1
php_prometheus.type=batch
php_prometheus.listen=127.0.0.1:19882
display_startup_errors=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
foreach (['function_metrics', 'flush_interval', 'gauge_expiry'] as $k) {
    echo $k, '=', ini_get('php_prometheus.' . $k), "\n";
}
$m = pp_scrape(19882);
var_dump(str_contains($m, ',type=""} 1'));
?>
--EXPECTF--
%Aphp_prometheus.type: invalid value "batch", expected api, worker or cron; using none%A
function_metrics=0
flush_interval=1000
gauge_expiry=15
bool(true)
