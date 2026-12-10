--TEST--
Type: worker sets function_metrics = 1 and nothing else; api keeps today's defaults
--INI--
php_prometheus.enable=1
php_prometheus.type=worker
php_prometheus.listen=127.0.0.1:19860
--FILE--
<?php
require __DIR__ . '/pp.inc';
foreach (['function_metrics', 'flush_interval', 'gauge_expiry', 'slot_idle_expiry'] as $k) {
    echo $k, '=', ini_get('php_prometheus.' . $k), "\n";
}
$m = pp_scrape(19860);
var_dump(str_contains($m, ',type="worker"} 1'));
?>
--EXPECT--
function_metrics=1
flush_interval=1000
gauge_expiry=15
slot_idle_expiry=300
bool(true)
