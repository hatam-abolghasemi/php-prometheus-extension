--TEST--
entrypoint_label_categories: functions of those categories get an entrypoint label, "" outside any entrypoint
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19838
php_prometheus.entrypoint_callers="Kernel::handleRaw"
; a category of the test's own: pp.inc's helpers sleep while waiting for the listener
php_prometheus.categories="probe:probe_*"
php_prometheus.entrypoint_label_categories=probe
--FILE--
<?php
require __DIR__ . '/pp.inc';
class Kernel { public function handleRaw($c) { return $c(); } }
function probe_io() { static $n = 0; return ++$n; }
function a() { probe_io(); return 1; }
function b() { probe_io(); probe_io(); return 2; }
$k = new Kernel;
$k->handleRaw('a');
$k->handleRaw('a');
$k->handleRaw('b');
probe_io();
$m = pp_scrape(19838);
var_dump((int) pp_value($m, 'php_function_calls_total{name="probe_io",category="probe",entrypoint="a",status="ok"}'));
var_dump((int) pp_value($m, 'php_function_calls_total{name="probe_io",category="probe",entrypoint="b",status="ok"}'));
var_dump((int) pp_value($m, 'php_function_calls_total{name="probe_io",category="probe",entrypoint="",status="ok"}'));
/* other categories have no entrypoint label */
var_dump((bool) preg_match('/^php_function_calls_total\{name="a",category="other",status="ok"\} 2$/m', $m));
var_dump(pp_value($m, 'php_category_calls_total{category="probe"}'));
?>
--EXPECT--
int(2)
int(2)
int(1)
bool(true)
string(1) "5"
