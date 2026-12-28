--TEST--
function_hook=execute: functions their own call frees (__call and __callStatic trampolines, closures) are read safely and counted
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19931
php_prometheus.function_hook=execute
; the JIT refuses a replaced zend_execute_ex with a startup warning
opcache.jit_buffer_size=0
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* a wrapper that forwards every call to its target, or does nothing */
class Wrap {
    private $t;
    function __construct($t) { $this->t = $t; }
    function __call($m, $a) { return is_object($this->t) ? call_user_func_array([$this->t, $m], $a) : null; }
    static function __callStatic($m, $a) { return $m; }
}
class Target { function id($x = 7) { return $x; } function fail() { throw new RuntimeException('no'); } }
$w = new Wrap(new Target);
var_dump($w->id(), (new Wrap(null))->id());
/* nested: the inner trampolines are allocated, not the engine's static one */
var_dump($w->id($w->id($w->id(3))));
var_dump(Wrap::anything(1), call_user_func([$w, 'id'], 5));
try { $w->fail(); } catch (RuntimeException $e) { echo "caught\n"; }
/* a closure whose last reference is its own call */
for ($i = 0; $i < 100; $i++) {
    $n = (function ($x) { return str_repeat('y', $x); })($i);
}
var_dump(strlen($n));
$m = pp_scrape(19931);
var_dump(pp_calls($m, 'Wrap::__call'), pp_calls($m, 'Wrap::__call', 'exception'), pp_calls($m, 'Wrap::__callStatic'));
var_dump(pp_calls($m, 'Target::id'), strpos($m, 'Wrap::id'), strpos($m, 'Wrap::anything'));
var_dump(preg_match('/^php_function_calls_total\{[^}]*\{closure\}[^\n]* 100$/m', $m));
?>
--EXPECT--
int(7)
NULL
int(3)
string(8) "anything"
int(5)
caught
int(99)
int(6)
int(1)
int(1)
int(5)
bool(false)
bool(false)
int(1)
