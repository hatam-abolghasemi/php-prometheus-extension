--TEST--
Interleaved fibers keep each call chain right (self mode)
--SKIPIF--
<?php if (PHP_VERSION_ID < 80100) die('skip Fibers need PHP 8.1'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19819
php_prometheus.mode=self
--FILE--
<?php
require __DIR__ . '/pp.inc';
function step() { Fiber::suspend(); }
function task() { step(); step(); usleep(20000); }
$a = new Fiber('task'); $b = new Fiber('task');
$a->start(); $b->start(); $a->resume(); $b->resume(); $a->resume(); $b->resume();
$m = pp_scrape(19819);
var_dump(pp_calls($m, 'task'), pp_calls($m, 'step'), pp_calls($m, 'usleep'));
var_dump((int) pp_value($m, 'php_prometheus_untimed_calls_total'));
/* usleep is task's child in the same fiber: task's self time excludes it */
var_dump(pp_sum($m, 'usleep') >= 0.04, pp_sum($m, 'task') < 0.04);
?>
--EXPECT--
int(2)
int(4)
int(2)
int(0)
bool(true)
bool(true)
