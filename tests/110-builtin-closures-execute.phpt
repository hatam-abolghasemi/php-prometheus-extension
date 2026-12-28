--TEST--
function_hook=execute: a closure over a built-in function or a magic method (Closure::fromCallable) is counted under its name
--SKIPIF--
<?php if (PHP_VERSION_ID < 70100) die('skip Closure::fromCallable needs PHP 7.1'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.functions=all
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19932
php_prometheus.function_hook=execute
; the JIT refuses a replaced zend_execute_ex with a startup warning
opcache.jit_buffer_size=0
--FILE--
<?php
require __DIR__ . '/pp.inc';
class Magic { function __call($m, $a) { return $m; } }
$read = Closure::fromCallable('file_get_contents');
var_dump(strlen($read(__FILE__)) > 0);
var_dump(strlen(Closure::fromCallable('file_get_contents')(__FILE__)) > 0);
$c = Closure::fromCallable([new Magic, 'mag' . 'ic']);
var_dump($c());
unset($c);
var_dump(Closure::fromCallable([new Magic, 'mag' . 'ic'])());
$f = function ($x) { return $x; };
var_dump($f->__invoke(4));
$m = pp_scrape(19932);
var_dump(pp_calls($m, 'file_get_contents') >= 2, pp_calls($m, 'Magic::__call'));
?>
--EXPECT--
bool(true)
bool(true)
string(5) "magic"
string(5) "magic"
int(4)
bool(true)
int(2)
