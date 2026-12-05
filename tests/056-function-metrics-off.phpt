--TEST--
function_metrics = 0 (the default): no function series but the entrypoint-labelled ones; categories and entrypoints stay
--INI--
php_prometheus.enable=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19862
php_prometheus.entrypoint_callers="Kernel::handleRaw"
; a category of the test's own: pp.inc's helpers sleep while waiting for the listener
php_prometheus.categories="probe:probe_*"
php_prometheus.entrypoint_label_categories=probe
--FILE--
<?php
require __DIR__ . '/pp.inc';
class Kernel { public function handleRaw($c) { return $c(); } }
function probe_io() { static $n = 0; return ++$n; }
function work() { static $n = 0; return ++$n; } // not trivial: opcache would drop the calls
function a() { probe_io(); work(); work(); return 1; }
$k = new Kernel;
$k->handleRaw('a');
$k->handleRaw('a');
$m = pp_scrape(19862);
/* no series of its own for a function outside entrypoint_label_categories, and no name="other" */
var_dump(preg_match('/^php_function_\w+\{name="(work|a|other)"/m', $m));
var_dump(strpos($m, 'php_prometheus_overflow_calls_total') === false);
/* the category totals still count every call */
var_dump(pp_value($m, 'php_category_calls_total{category="other"}') >= 6);
var_dump(pp_value($m, 'php_category_calls_total{category="probe"}'));
/* entrypoint-labelled functions keep their series */
var_dump((int) pp_value($m, 'php_function_calls_total{name="probe_io",category="probe",entrypoint="a",status="ok"}'));
/* and entrypoints are untouched */
var_dump(pp_ep_calls($m, 'a'));
?>
--EXPECT--
int(0)
bool(true)
bool(true)
string(1) "2"
int(2)
int(2)
