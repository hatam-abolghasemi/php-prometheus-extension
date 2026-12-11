--TEST--
entrypoint_liveness: calls in progress and how long the oldest has run, then the last call's end time
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19871
php_prometheus.entrypoint_callers=
php_prometheus.entrypoints="App\Handler::handle"
php_prometheus.entrypoint_liveness=1
--FILE--
<?php
namespace App { class Handler {
    public function handle($scrape) { usleep(300000); return $scrape ? \pp_scrape(19871) : ''; }
} }
namespace {
require __DIR__ . '/pp.inc';
/* scraped from inside the call: it is in progress */
$m = (new App\Handler)->handle(true);
var_dump(pp_value($m, 'php_entrypoints_in_progress{entrypoint="App\\\\Handler::handle"}'));
var_dump((float) pp_value($m, 'php_entrypoint_oldest_in_progress_seconds{entrypoint="App\\\\Handler::handle"}') >= 0.3);
/* after it ended: not in progress, and when it ended */
$m = pp_scrape(19871);
var_dump(pp_value($m, 'php_entrypoints_in_progress{entrypoint="App\\\\Handler::handle"}'));
var_dump(abs((float) pp_value($m, 'php_entrypoint_last_end_time_seconds{entrypoint="App\\\\Handler::handle"}') - microtime(true)) < 5);
var_dump(pp_value($m, 'php_prometheus_entrypoints_untracked_total'));
}
?>
--EXPECT--
string(1) "1"
bool(true)
NULL
bool(true)
string(1) "0"
