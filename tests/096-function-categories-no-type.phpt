--TEST--
function_categories: with type unset nothing changes, built-ins have their series
--INI--
php_prometheus.enable=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19909
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* a built-in of the fs category and a PDO query: the built-ins of the test */
function app_work() { static $n = 0; return ++$n; }
function app_db() { $p = new PDO('sqlite::memory:'); $p->exec('create table t(a)'); return 1; }
function app_fs() { $f = sys_get_temp_dir() . '/pp_fc_' . getmypid(); file_put_contents($f, 'x'); unlink($f); return 1; }
app_work(); app_db(); app_fs();
$m = pp_scrape(19909);
echo ini_get('php_prometheus.function_categories'), ' ', ini_get('php_prometheus.entrypoint_label_categories'), "\n";
var_dump(pp_calls($m, 'app_work'), pp_value($m, 'php_function_calls_total{name="file_put_contents",category="fs",status="ok"}'));
var_dump(pp_value($m, 'php_function_calls_total{name="PDO::exec",category="db",status="ok"}'));
var_dump(pp_series_count($m, 'php_function_calls_total{name="other"}'));
?>
--EXPECT--
all db,cache,http
int(1)
string(1) "1"
string(1) "1"
int(0)
