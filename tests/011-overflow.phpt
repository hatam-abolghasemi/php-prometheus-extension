--TEST--
Functions over max_functions are counted under name="other"
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19811
php_prometheus.mode=inclusive
php_prometheus.max_functions=64
--FILE--
<?php
require __DIR__ . '/pp.inc';
for ($i = 0; $i < 100; $i++) { eval("function f$i() {}"); }
for ($i = 0; $i < 100; $i++) { ("f$i")(); }
$m = pp_scrape(19811);
var_dump((int) pp_value($m, 'php_prometheus_functions_tracked'));
var_dump((int) pp_value($m, 'php_prometheus_overflow_calls_total') >= 36);
var_dump(pp_calls($m, 'other') >= 36);
?>
--EXPECT--
int(64)
bool(true)
bool(true)
