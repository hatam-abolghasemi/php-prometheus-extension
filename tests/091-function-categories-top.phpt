--TEST--
function_categories: built-ins take no top place with function_metrics = top; the rest of the application's functions fold into name="other"
--INI--
php_prometheus.enable=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.type=api
php_prometheus.function_series=2
php_prometheus.listen=127.0.0.1:19904
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* a side effect: opcache's optimizer drops a call to a function that only returns a constant */
function t1() { static $n = 0; return ++$n; }
function t2() { static $n = 0; return ++$n; }
function t3() { static $n = 0; return ++$n; }
function t4() { static $n = 0; return ++$n; }
function t5() { static $n = 0; return ++$n; }
function t6() { static $n = 0; return ++$n; }
function heavy() { $p = new PDO('sqlite::memory:'); for ($i = 0; $i < 50; $i++) { $p->exec('select ' . $i); usleep(200); } return 1; }
heavy(); t1(); t2(); t3(); t4(); t5(); t6();
$m = pp_scrape(19904);
/* the busiest built-ins (PDO::exec, usleep) would lead the time set in 2.0.0 */
var_dump(pp_series_count($m, 'php_function_calls_total{category="db"}'), pp_series_count($m, 'php_function_calls_total{category="other"}') > 0);
var_dump(pp_series_count($m, 'php_function_calls_total{name="usleep"}'), pp_series_count($m, 'php_function_calls_total{name="PDO::exec"}'));
var_dump(pp_series_count($m, 'php_function_calls_total{name="other",category="other"}'), pp_series_count($m, 'php_function_calls_total{name="other",category="db"}'));
var_dump(pp_value($m, 'php_category_calls_total{category="db"}'));
?>
--EXPECT--
int(0)
bool(true)
int(0)
int(0)
int(1)
int(0)
string(2) "51"
