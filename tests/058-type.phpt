--TEST--
Type: php_prometheus.type sets its settings' defaults; a setting written in php.ini wins, even with the built-in value
--INI--
php_prometheus.enable=1
php_prometheus.type=cron
; no linger in a test (the type sets 45)
php_prometheus.linger=0
php_prometheus.listen=127.0.0.1:19881
; written with the built-in value: still wins over the type's 0
php_prometheus.slot_idle_expiry=300
--FILE--
<?php
require __DIR__ . '/pp.inc';
foreach (['type', 'function_metrics', 'flush_interval', 'gauge_expiry', 'slot_idle_expiry', 'collect_cpu'] as $k) {
    echo $k, '=', ini_get('php_prometheus.' . $k), "\n";
}
function work() { usleep(1000); return 1; }
work();
$m = pp_scrape(19881);
var_dump(str_contains($m, ',type="cron"} 1'));
/* function_metrics = 1 and flush_interval = 0 from the type: counted as the call ends */
var_dump(pp_calls($m, 'work'));
?>
--EXPECT--
type=cron
function_metrics=1
flush_interval=0
gauge_expiry=0
slot_idle_expiry=300
collect_cpu=1
bool(true)
int(1)
