--TEST--
function_hook=execute: calls, exceptions and generator resumes with output sizes on
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19833
php_prometheus.mode=inclusive
php_prometheus.function_hook=execute
; the JIT refuses a replaced zend_execute_ex with a startup warning
opcache.jit_buffer_size=0
--FILE--
<?php
require __DIR__ . '/pp.inc';
function work($i) { return str_repeat('x', $i); }
function fail() { throw new RuntimeException('no'); }
function gen() { yield 1; yield 2; }
for ($i = 0; $i < 10; $i++) { work($i); }
try { fail(); } catch (RuntimeException $e) {}
/* a resumed generator's frame holds the Generator object where a call's
 * result would be: reading it as a value crashed, depending on the object's
 * handle number. 600 live generators cover every low byte of the handle. */
$n = 0; $keep = [];
for ($i = 0; $i < 600; $i++) { $keep[] = $g = gen(); foreach ($g as $v) { $n += $v; } }
$m = pp_scrape(19833);
var_dump(str_contains($m, 'function_hook="execute"'));
var_dump(pp_calls($m, 'work'), pp_calls($m, 'fail', 'exception'), pp_calls($m, 'gen'), $n);
?>
--EXPECT--
bool(true)
int(10)
int(1)
int(1800)
int(1800)
