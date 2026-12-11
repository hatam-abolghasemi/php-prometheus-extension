--TEST--
worker_lifecycle: the oldest live process's age and units of work, the highest memory, and memory_limit
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19872
php_prometheus.entrypoint_callers=
php_prometheus.entrypoints="App\Job::handle"
php_prometheus.worker_lifecycle=1
memory_limit=128M
--FILE--
<?php
namespace App { class Job {
    public function handle() { $this->sub(); return 1; }
    public function sub() { return (new Job2)->handle(); }
} class Job2 { public function handle() { return 2; } } }
namespace {
require __DIR__ . '/pp.inc';
$j = new App\Job;
$j->handle(); $j->handle(); $j->handle();
usleep(20000);
$m = pp_scrape(19872);
var_dump(pp_value($m, 'php_worker_units_handled_max'));
var_dump((float) pp_value($m, 'php_worker_age_seconds_max') > 0);
var_dump((int) pp_value($m, 'php_worker_memory_bytes_max') > 0);
var_dump(pp_value($m, 'php_memory_limit_bytes'));
}
?>
--EXPECT--
string(1) "3"
bool(true)
bool(true)
string(9) "134217728"
