--TEST--
function_metrics = top: series for the N functions with the most own time and the N retaining the most memory; the rest in name="other"; the set is sticky
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19864
php_prometheus.function_metrics=top
php_prometheus.function_series=2
; inclusive with usleep not observed: the ranking rests on fixed sleeps, not on
; how fast a loop runs (opcache, the JIT), and usleep is no candidate itself
php_prometheus.mode=inclusive
php_prometheus.exclude=usleep
--FILE--
<?php
require __DIR__ . '/pp.inc';
function spin() { usleep(400000); }
function slow_a() { usleep(200000); }
function slow_b() { usleep(100000); }
function keep() { $GLOBALS['kept'][] = str_repeat('x', 300000); }
function tiny() { return mt_rand(); }   /* not a constant: opcache would inline it */
slow_a();
slow_b();
keep(); keep(); keep();
for ($i = 0; $i < 50; $i++) { tiny(); }
$m = pp_scrape(19864);
var_dump(pp_calls($m, 'slow_a'), pp_calls($m, 'slow_b'), pp_calls($m, 'keep'));
var_dump(pp_value($m, 'php_function_calls_total{name="tiny"}'));
/* tiny is in its category's name="other", so totals stay exact */
var_dump((int) pp_value($m, 'php_function_calls_total{name="other",category="other",status="ok"}') >= 50);

/* spin becomes the slowest of all: the time set is full, so it waits */
spin();
$m = pp_scrape(19864);
var_dump(pp_value($m, 'php_function_calls_total{name="spin"}'));
var_dump(pp_calls($m, 'slow_a'), pp_calls($m, 'slow_b'));
?>
--EXPECT--
int(1)
int(1)
int(3)
NULL
bool(true)
NULL
int(1)
int(1)
