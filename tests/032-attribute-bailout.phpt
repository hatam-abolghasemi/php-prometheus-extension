--TEST--
A fatal error inside an attribute's constructor ends every open call as abort, without crashing
--SKIPIF--
<?php if (PHP_VERSION_ID < 80000) die('skip attributes need PHP 8.0');
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19832
php_prometheus.mode=inclusive
php_prometheus.app_constructors=1
memory_limit=16M
display_errors=0
--FILE--
<?php
require __DIR__ . '/pp.inc';
#[Attribute]
class Hog { public function __construct() { hog(); } }
function hog() { $a = []; while (true) { $a[] = str_repeat('x', 1 << 20); } }
#[Hog]
class Target {}
function outer() { (new ReflectionClass(Target::class))->getAttributes()[0]->newInstance(); }
register_shutdown_function(function () {
    ini_set('memory_limit', '-1');
    $m = pp_scrape(19832);
    var_dump(pp_calls($m, 'outer', 'abort'), pp_calls($m, 'Hog::__construct', 'abort'), pp_calls($m, 'hog', 'abort'));
    var_dump(pp_value($m, 'php_errors_total{level="error"}'));
});
outer();
?>
--EXPECT--
int(1)
int(1)
int(1)
string(1) "1"
