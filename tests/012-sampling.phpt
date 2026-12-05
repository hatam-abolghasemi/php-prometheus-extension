--TEST--
Sampling times 1 in N calls but counts every call
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19812
php_prometheus.mode=inclusive
php_prometheus.sample_rate=4
php_prometheus.duration_histogram=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
function f() { static $n = 0; return ++$n; }
for ($i = 0; $i < 4000; $i++) { f(); }
$m = pp_scrape(19812);
$n = pp_count($m, 'f');
var_dump(pp_calls($m, 'f'), $n > 700 && $n < 1300);
?>
--EXPECT--
int(4000)
bool(true)
