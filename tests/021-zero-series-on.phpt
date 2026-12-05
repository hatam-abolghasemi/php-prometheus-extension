--TEST--
zero_series=1 writes every known label value, even at 0
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19821
php_prometheus.mode=inclusive
php_prometheus.zero_series=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
function work() { static $n = 0; return ++$n; }
work();
$m = pp_scrape(19821);
var_dump(pp_value($m, 'php_function_calls_total{name="work",status="exception"}'));
var_dump(pp_value($m, 'php_function_calls_total{name="other",status="ok"}'));
var_dump(pp_value($m, 'php_category_calls_total{category="db"}'), pp_value($m, 'php_errors_total{level="warning"}'));
?>
--EXPECT--
string(1) "0"
string(1) "0"
string(1) "0"
string(1) "0"
