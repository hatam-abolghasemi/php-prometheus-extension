--TEST--
Exceptions are recorded on every frame they unwind
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19807
php_prometheus.mode=inclusive
--FILE--
<?php
require __DIR__ . '/pp.inc';
function thrower() { throw new RuntimeException('x'); }
function middle() { thrower(); }
function catcher() { try { middle(); } catch (RuntimeException $e) {} }
catcher(); catcher();
$m = pp_scrape(19807);
var_dump(pp_calls($m, 'thrower', 'exception'), pp_calls($m, 'middle', 'exception'));
var_dump(pp_calls($m, 'catcher', 'ok'), pp_calls($m, 'catcher', 'exception'));
?>
--EXPECT--
int(2)
int(2)
int(2)
int(0)
