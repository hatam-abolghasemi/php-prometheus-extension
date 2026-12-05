--TEST--
Leaf mode records only calls that called no observed function
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19802
php_prometheus.mode=leaf
--FILE--
<?php
require __DIR__ . '/pp.inc';
function inner() { static $n = 0; return ++$n; }
function outer() { return inner() + strlen('x'); }
for ($i = 0; $i < 3; $i++) { outer(); }
$m = pp_scrape(19802);
var_dump(pp_calls($m, 'inner'));
var_dump(pp_value($m, 'php_function_calls_total{name="outer",status="ok"}'));
?>
--EXPECT--
int(3)
NULL
