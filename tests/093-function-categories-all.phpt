--TEST--
function_categories: all gives every category its function series, as without it
--INI--
php_prometheus.enable=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.type=api
php_prometheus.function_categories=all
php_prometheus.listen=127.0.0.1:19906
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* a built-in of the fs category and a PDO query: the built-ins of the test */
function app_work() { static $n = 0; return ++$n; }
function app_db() { $p = new PDO('sqlite::memory:'); $p->exec('create table t(a)'); return 1; }
function app_fs() { $f = sys_get_temp_dir() . '/pp_fc_' . getmypid(); file_put_contents($f, 'x'); unlink($f); return 1; }
app_work(); app_db(); app_fs();
$m = pp_scrape(19906);
var_dump(pp_calls($m, 'app_work'), pp_value($m, 'php_function_calls_total{name="file_put_contents",category="fs",status="ok"}'));
var_dump(pp_value($m, 'php_function_calls_total{name="PDO::exec",category="db",status="ok"}'), pp_value($m, 'php_function_calls_total{name="PDO::__construct",category="db",status="ok"}'));
var_dump(pp_value($m, 'php_category_calls_total{category="db"}'));
?>
--EXPECT--
int(1)
string(1) "1"
string(1) "1"
string(1) "1"
string(1) "2"
