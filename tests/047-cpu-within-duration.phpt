--TEST--
CPU time never exceeds the duration, for functions and entrypoints, however short the call
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19851
php_prometheus.mode=self
php_prometheus.collect_cpu=1
php_prometheus.cpu_min_duration=0
php_prometheus.entrypoint_callers="Kernel::handleRaw"
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* side effects: opcache removes calls to pure functions */
function work() { static $n = 0; for ($i = 0; $i < 20; $i++) { $n++; } return $n; }
class Controller { public function index() { return work(); } }
class Kernel { public function handleRaw($c) { return call_user_func_array($c, []); } }
$k = new Kernel; $ctl = new Controller;
for ($i = 0; $i < 3000; $i++) { $k->handleRaw([$ctl, 'index']); }
$m = pp_scrape(19851);
$fn = function ($metric, $name) use ($m) { return (float) pp_value($m, "php_function_{$metric}{name=\"$name\"}"); };
foreach (['work', 'Controller::index', 'Kernel::handleRaw'] as $n) {
    var_dump($fn('cpu_calls_total', $n) > 0 && $fn('cpu_seconds_total', $n) <= $fn('duration_seconds_total', $n));
}
var_dump(pp_ep_calls($m, 'Controller::index'));
var_dump(pp_ep($m, 'cpu_seconds_total', 'Controller::index') <= pp_ep($m, 'duration_seconds_total', 'Controller::index'));
?>
--EXPECT--
bool(true)
bool(true)
bool(true)
int(3000)
bool(true)
