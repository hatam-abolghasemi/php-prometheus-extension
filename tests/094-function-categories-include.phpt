--TEST--
function_categories: a function named by include keeps its series, whatever its category
--INI--
php_prometheus.enable=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.type=api
php_prometheus.include=PDO::exec,app_work
php_prometheus.listen=127.0.0.1:19907
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* a built-in of the fs category and a PDO query: the built-ins of the test */
function app_work() { static $n = 0; return ++$n; }
function app_db() { $p = new PDO('sqlite::memory:'); $p->exec('create table t(a)'); return 1; }
function app_fs() { $f = sys_get_temp_dir() . '/pp_fc_' . getmypid(); file_put_contents($f, 'x'); unlink($f); return 1; }
app_work(); app_db(); app_fs();
$m = pp_scrape(19907);
var_dump(pp_calls($m, 'app_work'), pp_value($m, 'php_function_calls_total{name="PDO::exec",category="db",status="ok"}'));
/* the rest of include's world is hidden, as before */
var_dump(pp_series_count($m, 'php_function_calls_total{name="PDO::__construct"}'), pp_series_count($m, 'php_function_calls_total{name="file_put_contents"}'));
/* no name="other" series for a category outside the list */
var_dump(pp_series_count($m, 'php_function_calls_total{name="other",category="db"}'), pp_series_count($m, 'php_function_calls_total{name="other",category="fs"}'));
var_dump(pp_value($m, 'php_category_calls_total{category="db"}'));
?>
--EXPECT--
int(1)
string(1) "1"
int(0)
int(0)
int(0)
int(0)
string(1) "2"
