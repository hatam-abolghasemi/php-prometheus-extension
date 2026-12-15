--TEST--
entrypoint_label_categories: set to db under a type, the per-endpoint series of database functions are back, function_categories stays other
--INI--
php_prometheus.enable=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.type=api
php_prometheus.entrypoint_label_categories=db
php_prometheus.entrypoint_callers="Kernel::handleRaw"
php_prometheus.listen=127.0.0.1:19913
--FILE--
<?php
require __DIR__ . '/pp.inc';
class Kernel { public function handleRaw($c) { return $c(); } }
function app_db() { $p = new PDO('sqlite::memory:'); $p->exec('create table t(a)'); return 1; }
$k = new Kernel;
$k->handleRaw('app_db');
$k->handleRaw('app_db');
$m = pp_scrape(19913);
var_dump(ini_get('php_prometheus.function_categories'));
var_dump(pp_value($m, 'php_function_calls_total{name="PDO::exec",category="db",entrypoint="app_db",status="ok"}'));
/* only the labelled ones: no series of PDO::exec without an entrypoint */
var_dump(pp_series_count($m, 'php_function_calls_total{name="PDO::exec",entrypoint="app_db"}'), pp_series_count($m, 'php_function_calls_total{name="PDO::exec",category="db"}'));
var_dump(pp_value($m, 'php_category_calls_total{category="db"}'));
?>
--EXPECT--
string(5) "other"
string(1) "2"
int(1)
int(1)
string(1) "4"
