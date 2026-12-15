--TEST--
function_categories: with type = api only the application's functions get function series; built-ins stay in the category totals
--INI--
php_prometheus.enable=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.type=api
php_prometheus.listen=127.0.0.1:19901
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* a built-in of the fs category and a PDO query: the built-ins of the test */
function app_work() { static $n = 0; return ++$n; }
function app_db() { $p = new PDO('sqlite::memory:'); $p->exec('create table t(a)'); return 1; }
function app_fs() { $f = sys_get_temp_dir() . '/pp_fc_' . getmypid(); file_put_contents($f, 'x'); unlink($f); return 1; }
app_work(); app_db(); app_fs();
$m = pp_scrape(19901);
echo ini_get('php_prometheus.function_categories'), "\n";
var_dump(pp_calls($m, 'app_work'), pp_calls($m, 'app_db'), pp_calls($m, 'app_fs'));
/* no series of a built-in category, not even name="other" */
var_dump(pp_series_count($m, 'php_function_calls_total{category="fs"}'), pp_series_count($m, 'php_function_calls_total{category="db"}'));
var_dump(pp_series_count($m, 'php_function_calls_total{name="PDO::exec"}'), pp_series_count($m, 'php_function_calls_total{name="file_put_contents"}'));
/* ... and still counted in their category: PDO::__construct and PDO::exec; file_put_contents and the scrape's own reads */
var_dump(pp_value($m, 'php_category_calls_total{category="db"}'), (int) pp_value($m, 'php_category_calls_total{category="fs"}') >= 1);
var_dump(pp_series_count($m, 'php_function_duration_seconds_total{category="db"}'));
?>
--EXPECT--
other
int(1)
int(1)
int(1)
int(0)
int(0)
int(0)
int(0)
string(1) "2"
bool(true)
int(0)
