--TEST--
An attribute's constructor run by ReflectionAttribute::newInstance is observed without crashing (php-src #81430 on 8.1.0 to 8.1.2)
--SKIPIF--
<?php if (PHP_VERSION_ID < 80000) die('skip attributes need PHP 8.0');
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19831
php_prometheus.mode=inclusive
php_prometheus.app_constructors=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
#[Attribute]
class Marker { public $v; public function __construct(string $v) { $this->v = helper($v); } }
function helper(string $s): string { return strtoupper($s); }
#[Marker('a')]
class Target {}
/* the attribute's constructor and helper() end while outer() is open below
 * the engine's stack-allocated dummy frame: where 8.1.0 to 8.1.2 crashed */
function outer() { return (new ReflectionClass(Target::class))->getAttributes()[0]->newInstance()->v; }
var_dump(outer());
$m = pp_scrape(19831);
var_dump(pp_calls($m, 'outer'), pp_calls($m, 'helper'), pp_calls($m, 'Marker::__construct'));
?>
--EXPECT--
string(1) "A"
int(1)
int(1)
int(1)
