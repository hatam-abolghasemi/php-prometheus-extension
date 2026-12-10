--TEST--
Named entrypoints: a matching function outside the app's code (excluded) still counts as an entrypoint only
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19885
php_prometheus.exclude=Job::handle
php_prometheus.entrypoints="Job::handle"
--FILE--
<?php
require __DIR__ . '/pp.inc';
class Job { public function handle() { usleep(1000); return 1; } }
(new Job)->handle();
(new Job)->handle();
$m = pp_scrape(19885);
var_dump(pp_ep_calls($m, 'Job::handle'), pp_calls($m, 'Job::handle'));
?>
--EXPECT--
int(2)
int(0)
