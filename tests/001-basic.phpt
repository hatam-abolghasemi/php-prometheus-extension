--TEST--
Every call of a function is counted, with its duration
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19801
php_prometheus.mode=inclusive
php_prometheus.duration_histogram=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
function work() { static $n = 0; return ++$n; }
for ($i = 0; $i < 5; $i++) { work(); }
$m = pp_scrape(19801);
var_dump(extension_loaded('php_prometheus'));
var_dump(pp_calls($m, 'work'), pp_count($m, 'work'), pp_sum($m, 'work') > 0);
var_dump((float) pp_value($m, 'php_function_duration_seconds{name="work"}') > 0);
var_dump(pp_value($m, 'php_prometheus_info{version="' . phpversion('php_prometheus') . '",php_version="' . PHP_VERSION . '",mode="inclusive"}'));
?>
--EXPECT--
bool(true)
int(5)
int(5)
bool(true)
bool(true)
string(1) "1"
