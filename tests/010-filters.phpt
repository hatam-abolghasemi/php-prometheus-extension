--TEST--
include limits named series; exclude stops observation entirely
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19810
php_prometheus.mode=leaf
php_prometheus.include=keep*,parent
php_prometheus.exclude=skipped
--FILE--
<?php
require __DIR__ . '/pp.inc';
function keep_me() { static $n = 0; return ++$n; }
function not_listed() { static $n = 0; return ++$n; }
function skipped() { static $n = 0; return ++$n; }
function parent() { skipped(); }
keep_me(); not_listed(); not_listed(); parent();
$m = pp_scrape(19810);
var_dump(pp_calls($m, 'keep_me'));
var_dump(pp_value($m, 'php_function_calls_total{name="not_listed",status="ok"}'));
var_dump(pp_calls($m, 'other') >= 2);
var_dump(pp_value($m, 'php_function_calls_total{name="skipped",status="ok"}'));
/* skipped() is not observed, so parent() is still a leaf */
var_dump(pp_calls($m, 'parent'));
?>
--EXPECT--
int(1)
NULL
bool(true)
NULL
int(1)
