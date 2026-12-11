--TEST--
type = api: function_metrics = top and caller_categories = db,cache,http; caller pairs outside the top set become caller="other" per function
--INI--
php_prometheus.enable=1
php_prometheus.type=api
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19867
php_prometheus.categories="db:App\Db\*"
php_prometheus.function_series=1
--FILE--
<?php
namespace App\Db { function query($n) { $x = 0; for ($i = 0; $i < $n; $i++) { $x += $i; } return $x; } }
namespace App { function heavy() { return Db\query(2000000); } function light() { return Db\query(10); } function lighter() { return Db\query(1); } }
namespace {
require __DIR__ . '/pp.inc';
foreach (['function_metrics', 'caller_categories'] as $k) {
    echo $k, '=', ini_get('php_prometheus.' . $k), "\n";
}
App\heavy();
App\light(); App\light();
App\lighter();
$m = pp_scrape(19867);
$c = function ($caller) use ($m) {
    return pp_value($m, "php_caller_calls_total{name=\"App\\\\Db\\\\query\",category=\"db\",caller=\"$caller\",status=\"ok\"}");
};
var_dump($c('App\\\\heavy'), $c('other'), $c('App\\\\light'));
}
?>
--EXPECT--
function_metrics=top
caller_categories=db,cache,http
string(1) "1"
string(1) "3"
NULL
