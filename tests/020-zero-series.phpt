--TEST--
By default series whose value is 0 are not written, and histograms are off
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19820
php_prometheus.mode=inclusive
php_prometheus.app_categories=db,cache,http,net,fs,proc,sleep,json
--FILE--
<?php
require __DIR__ . '/pp.inc';
function work() { static $n = 0; return ++$n; }
work(); json_encode([1]);
$m = pp_scrape(19820);
var_dump(pp_calls($m, 'work'));
var_dump(str_contains($m, 'name="work",category="other",status="exception"'), str_contains($m, 'name="work",category="other",status="abort"'));
var_dump(str_contains($m, '{name="other"'), str_contains($m, 'category="db"'), str_contains($m, 'level="warning"'));
var_dump(str_contains($m, 'category="json"'), str_contains($m, '_histogram'), str_contains($m, '_bucket'));
?>
--EXPECT--
int(1)
bool(false)
bool(false)
bool(false)
bool(false)
bool(false)
bool(true)
bool(false)
bool(false)
