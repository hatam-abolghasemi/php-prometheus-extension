--TEST--
entrypoint_label_categories: type = cron sets it empty, so no function series carries an entrypoint label
--INI--
php_prometheus.enable=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.type=cron
; no linger in a test (the type sets 45)
php_prometheus.linger=0
php_prometheus.entrypoint_callers="Kernel::handleRaw"
php_prometheus.listen=127.0.0.1:19912
--FILE--
<?php
require __DIR__ . '/pp.inc';
class Kernel { public function handleRaw($c) { return $c(); } }
function app_db() { $p = new PDO('sqlite::memory:'); $p->exec('create table t(a)'); return 1; }
$k = new Kernel;
$k->handleRaw('app_db');
$k->handleRaw('app_db');
$m = pp_scrape(19912);
var_dump(ini_get('php_prometheus.entrypoint_label_categories'));
var_dump(pp_series_count($m, 'php_function_calls_total{entrypoint="app_db"}'), pp_series_count($m, 'php_function_calls_total{name="PDO::exec"}'));
/* the entrypoint's own series and the category totals are there */
var_dump(pp_ep_calls($m, 'app_db'), pp_value($m, 'php_category_calls_total{category="db"}'));
var_dump(pp_value($m, 'php_entrypoint_function_calls_total{entrypoint="app_db"}'));
?>
--EXPECT--
string(0) ""
int(0)
int(0)
int(2)
string(1) "4"
string(1) "4"
