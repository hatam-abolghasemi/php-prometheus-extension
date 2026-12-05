--TEST--
The smallest limits: a call stack deeper than max_stack and more functions than max_functions keep counting
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19835
php_prometheus.mode=self
php_prometheus.max_functions=64
php_prometheus.max_stack=64
--FILE--
<?php
require __DIR__ . '/pp.inc';
function deep($n) { return $n ? deep($n - 1) + 1 : 0; }
var_dump(deep(300));
for ($i = 0; $i < 100; $i++) { eval("function g$i() { return deep(3); }"); }
for ($i = 0; $i < 100; $i++) { ("g$i")(); }
$c = function () { return gen_all(); };
function gen_all() { foreach ((function () { yield 1; yield 2; })() as $v) {} return $v; }
var_dump($c());
$m = pp_scrape(19835);
var_dump(pp_calls($m, 'deep') + pp_calls($m, 'other') >= 301);
var_dump((int) pp_value($m, 'php_prometheus_untimed_calls_total') > 0);
var_dump((int) pp_value($m, 'php_prometheus_functions_tracked'));
?>
--EXPECT--
int(300)
int(2)
bool(true)
bool(true)
int(64)
