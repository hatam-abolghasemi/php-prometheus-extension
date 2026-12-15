--TEST--
function_categories: type = worker (function_metrics = 1) keeps built-ins out of the function series, and of the tracked slots
--INI--
php_prometheus.enable=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.type=worker
php_prometheus.entrypoint_liveness=0
php_prometheus.listen=127.0.0.1:19902
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* a built-in of the fs category and a PDO query: the built-ins of the test */
function app_work() { static $n = 0; return ++$n; }
function app_db() { $p = new PDO('sqlite::memory:'); $p->exec('create table t(a)'); return 1; }
function app_fs() { $f = sys_get_temp_dir() . '/pp_fc_' . getmypid(); file_put_contents($f, 'x'); unlink($f); return 1; }
app_work(); app_db(); app_fs();
$m = pp_scrape(19902);
echo ini_get('php_prometheus.function_metrics'), ' ', ini_get('php_prometheus.function_categories'), "\n";
var_dump(pp_calls($m, 'app_work'), pp_calls($m, 'app_db'));
var_dump(pp_series_count($m, 'php_function_calls_total{category="fs"}'), pp_series_count($m, 'php_function_calls_total{category="db"}'));
var_dump(pp_value($m, 'php_category_calls_total{category="db"}'));
/* the named slots: app_work, app_db, app_fs and the helpers of pp.inc, none of the built-ins */
var_dump((int) pp_value($m, 'php_prometheus_functions_tracked') <= 6);
?>
--EXPECT--
1 other
int(1)
int(1)
int(0)
int(0)
string(1) "2"
bool(true)
