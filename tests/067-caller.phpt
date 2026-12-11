--TEST--
caller_categories: calls of those categories by the nearest observed function below them; unobserved frames between are skipped
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19866
php_prometheus.categories="db:App\Db\*"
php_prometheus.caller_categories=db
php_prometheus.exclude="Vendor\*"
--FILE--
<?php
namespace App\Db { function query($q) { if ($q === 'bad') { throw new \RuntimeException('x'); } return 1; } }
namespace Vendor { class Orm { public function fetch($q) { return \App\Db\query($q); } } }
namespace App {
class Repo {
    public function find() { return (new \Vendor\Orm)->fetch('ok'); }   /* through an unobserved frame */
    public function broken() { try { \App\Db\query('bad'); } catch (\RuntimeException $e) {} }
}
}
namespace {
require __DIR__ . '/pp.inc';
$r = new App\Repo;
$r->find(); $r->find(); $r->find();
$r->broken();
\App\Db\query('ok');                 /* top-level code: caller="" */
$m = pp_scrape(19866);
$c = function ($caller, $st = 'ok') use ($m) {
    return pp_value($m, "php_caller_calls_total{name=\"App\\\\Db\\\\query\",category=\"db\",caller=\"$caller\",status=\"$st\"}");
};
var_dump($c('App\\\\Repo::find'), $c('App\\\\Repo::broken', 'exception'), $c(''));
var_dump(pp_value($m, 'php_caller_duration_seconds_total{name="App\\\\Db\\\\query",caller="App\\\\Repo::find"}') !== null);
/* the function's own and category counts are not doubled */
var_dump(pp_value($m, 'php_category_calls_total{category="db"}'));
}
?>
--EXPECT--
string(1) "3"
string(1) "1"
string(1) "1"
bool(true)
string(1) "5"
