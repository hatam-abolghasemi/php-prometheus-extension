--TEST--
function_categories: an unknown category name warns and falls back to all, not to no category
--INI--
php_prometheus.enable=1
php_prometheus.type=api
php_prometheus.function_categories=other,nosuch
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19916
display_startup_errors=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
function app_work() { static $n = 0; return ++$n; }
app_work();
$f = sys_get_temp_dir() . '/pp_fc_' . getmypid();
file_put_contents($f, 'x');
unlink($f);
$m = pp_scrape(19916);
/* all: the application's function and the built-in both have series */
var_dump(pp_calls($m, 'app_work'), pp_value($m, 'php_function_calls_total{name="file_put_contents",category="fs",status="ok"}'));
?>
--EXPECTF--
%Aphp_prometheus.function_categories: invalid value "other,nosuch", expected "all" or a comma-separated list of categories; using "all"%A
int(1)
string(1) "1"
