--TEST--
Idle slots are recycled when the table is over 90% full; category totals never go down
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
; counts as each call ends, so a scrape mid-request sees them
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19828
php_prometheus.max_functions=64
php_prometheus.slot_idle_expiry=1
php_prometheus.categories="rc:rc_*"
--FILE--
<?php
require __DIR__ . '/pp.inc';
for ($i = 0; $i < 70; $i++) {
    eval("function rc_$i() { static \$n = 0; return ++\$n; }");
}
function call_all() { for ($i = 0; $i < 70; $i++) { ("rc_$i")(); } }
$cat = function ($m) { return (int) pp_value($m, 'php_category_calls_total{category="rc"}'); };
$recycled = function ($m) { return (int) pp_value($m, 'php_prometheus_recycled_slots_total'); };

call_all();
$m1 = pp_scrape(19828);            /* the table is full: some rc_* are counted as "other" */
usleep(1200000);
$m2 = pp_scrape(19828);            /* idle for over 1 s: slots are marked for recycling */
usleep(1200000);
$m3 = pp_scrape(19828);            /* after the grace period: folded and freed */
echo "full, then recycled\n";
var_dump((int) pp_value($m1, 'php_prometheus_functions_tracked') === 64);
var_dump($recycled($m1), $recycled($m3) >= 1);
echo "category totals never go down\n";
var_dump($cat($m1), $cat($m2), $cat($m3));

eval('function rc_new() { static $n = 0; return ++$n; }');
rc_new();
call_all();                        /* recycled functions resolve their slot again */
$m4 = pp_scrape(19828);
echo "a new function gets a freed slot; nothing is lost or counted twice\n";
var_dump(pp_calls($m4, 'rc_new'));
var_dump($cat($m4));
var_dump((int) pp_value($m4, 'php_prometheus_functions_tracked') <= 64);
?>
--EXPECT--
full, then recycled
bool(true)
int(0)
bool(true)
category totals never go down
int(70)
int(70)
int(70)
a new function gets a freed slot; nothing is lost or counted twice
int(1)
int(141)
bool(true)
