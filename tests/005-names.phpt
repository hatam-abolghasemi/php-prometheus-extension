--TEST--
Closures, methods, static methods and anonymous classes get bounded names
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19805
php_prometheus.mode=inclusive
--FILE--
<?php
namespace App;
require __DIR__ . '/pp.inc';
class Repo { public function find() { static $n = 0; return ++$n; } public static function make() { static $n = 0; return ++$n; } }
trait T { public function t() { static $n = 0; return ++$n; } }
class UsesT { use T; }
$line = __LINE__ + 1;
$c = function () { return 1; };
$c(); $c();
(new Repo)->find(); Repo::make(); (new UsesT)->t();
$anon = new class { public function run() { static $n = 0; return ++$n; } };
$anon->run();
$m = \pp_scrape(19805);
var_dump(\pp_calls($m, '{closure}@' . str_replace('\\', '\\\\', __FILE__) . ":$line"));
var_dump(\pp_calls($m, 'App\\\\Repo::find'), \pp_calls($m, 'App\\\\Repo::make'), \pp_calls($m, 'App\\\\UsesT::t'));
var_dump((bool) preg_match('/name="class@anonymous@[^"]*005-names\.php:\d+::run",category="other",status="ok"\} 1/', $m));
?>
--EXPECT--
int(2)
int(1)
int(1)
int(1)
bool(true)
