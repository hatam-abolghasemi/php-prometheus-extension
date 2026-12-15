--TEST--
function_categories: a function matched by a categories rule keeps its series
--INI--
php_prometheus.enable=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.type=api
php_prometheus.categories="probe:probe_*,PDO::exec"
php_prometheus.listen=127.0.0.1:19908
--FILE--
<?php
require __DIR__ . '/pp.inc';
function probe_io() { static $n = 0; return ++$n; }
function app_db() { $p = new PDO('sqlite::memory:'); $p->exec('create table t(a)'); return 1; }
probe_io(); probe_io(); app_db();
$m = pp_scrape(19908);
var_dump(pp_value($m, 'php_function_calls_total{name="probe_io",category="probe",status="ok"}'));
/* a rule that sends a built-in to another category (here PDO::exec to probe) names it too */
var_dump(pp_value($m, 'php_function_calls_total{name="PDO::exec",category="probe",status="ok"}'));
/* a built-in no rule names stays out */
var_dump(pp_series_count($m, 'php_function_calls_total{name="PDO::__construct"}'));
var_dump(pp_value($m, 'php_category_calls_total{category="db"}'));
?>
--EXPECT--
string(1) "2"
string(1) "1"
int(0)
string(1) "1"
