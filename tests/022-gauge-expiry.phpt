--TEST--
The last-value gauge is left out once a function has been idle for gauge_expiry; its counters stay
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19822
php_prometheus.mode=inclusive
php_prometheus.gauge_expiry=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
function work() { static $n = 0; return ++$n; }
work();
$m = pp_scrape(19822);
var_dump(pp_value($m, 'php_function_duration_seconds{name="work"}') !== null);
sleep(2);
$m = pp_scrape(19822);
var_dump(pp_value($m, 'php_function_duration_seconds{name="work"}'), pp_calls($m, 'work'));
var_dump(pp_value($m, 'php_function_duration_seconds_total{name="work"}') !== null);
work();
$m = pp_scrape(19822);
var_dump(pp_value($m, 'php_function_duration_seconds{name="work"}') !== null, pp_calls($m, 'work'));
?>
--EXPECT--
bool(true)
NULL
int(1)
bool(true)
bool(true)
int(2)
