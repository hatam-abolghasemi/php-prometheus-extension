--TEST--
Entrypoints have their own region: functions over max_functions don't crowd them out; over max_entrypoints they are entrypoint="other"
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19839
php_prometheus.max_functions=64
php_prometheus.max_entrypoints=16
php_prometheus.entrypoint_callers="Kernel::handleRaw"
--FILE--
<?php
require __DIR__ . '/pp.inc';
class Kernel { public function handleRaw($c) { return $c(); } }
/* fill the function table first */
for ($i = 0; $i < 100; $i++) {
    eval("function f$i() { static \$n = 0; return ++\$n; }");
    ("f$i")();
}
$k = new Kernel;
for ($i = 0; $i < 20; $i++) {
    eval("function route$i() { static \$n = 0; return ++\$n; }");
    $k->handleRaw("route$i");
}
$m = pp_scrape(19839);
$total = 0;
preg_match_all('/^php_entrypoint_calls_total\{entrypoint="([^"]+)",status="ok"\} (\d+)$/m', $m, $x);
foreach ($x[2] as $n) { $total += (int) $n; }
var_dump($total, pp_ep_calls($m, 'route0'), pp_ep_calls($m, 'other'));
var_dump(pp_value($m, 'php_prometheus_entrypoints_tracked'), pp_value($m, 'php_prometheus_max_entrypoints'));
var_dump(pp_value($m, 'php_prometheus_functions_tracked'));
?>
--EXPECT--
int(20)
int(1)
int(4)
string(2) "16"
string(2) "16"
string(2) "64"
