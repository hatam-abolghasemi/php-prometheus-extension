--TEST--
connections: curl transfers, new and reused connections, phases, curl_multi, failed connects
--SKIPIF--
<?php if (!function_exists('curl_init') || !function_exists('proc_open')) die('skip curl and proc_open'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19845
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* a string command: arrays need PHP 7.4; exec, so proc_terminate() reaches php */
$srv = proc_open('exec ' . escapeshellarg(PHP_BINARY) . ' -n ' . escapeshellarg(__DIR__ . '/fixtures/keepalive.php') . ' 19846',
    [['pipe', 'r'], ['file', '/dev/null', 'w'], ['file', '/dev/null', 'w']], $pipes);
pp_wait_listen(19846);

/* one handle twice: the second transfer reuses the connection */
$h = curl_init('http://user:secret@127.0.0.1:19846/a?token=secret');
curl_setopt($h, CURLOPT_RETURNTRANSFER, true);
curl_exec($h);
curl_setopt($h, CURLOPT_URL, 'http://127.0.0.1:19846/b');
curl_exec($h);

$mh = curl_multi_init();
foreach ([1, 2] as $i) {
    $x = curl_init("http://127.0.0.1:19846/m$i");
    curl_setopt($x, CURLOPT_RETURNTRANSFER, true);
    curl_setopt($x, CURLOPT_FRESH_CONNECT, true); /* on a busy machine the first can end before the second connects */
    curl_multi_add_handle($mh, $x);
}
do {
    curl_multi_exec($mh, $running);
    curl_multi_select($mh, 0.1);
    while (curl_multi_info_read($mh)) {}
} while ($running);

$bad = curl_init('http://127.0.0.1:1/');
curl_setopt($bad, CURLOPT_RETURNTRANSFER, true);
curl_exec($bad);

$m = pp_scrape(19845);
proc_terminate($srv);
$t = 'target="http://127.0.0.1:19846"';
var_dump(pp_value($m, "php_http_client_requests_total{{$t},connection=\"new\"}"),
    pp_value($m, "php_http_client_requests_total{{$t},connection=\"reused\"}"));
var_dump(pp_value($m, "php_connections_opened_total{type=\"http\",{$t},status=\"ok\"}"),
    pp_value($m, 'php_connections_opened_total{type="http",target="http://127.0.0.1:1",status="error"}'));
var_dump((float) pp_value($m, "php_http_client_phase_seconds_total{{$t},phase=\"ttfb\"}") > 0,
    pp_value($m, "php_http_client_phase_seconds_total{{$t},phase=\"tls\"}"));
var_dump(strpos($m, 'secret'), strpos($m, '127.0.0.1:1"} '));
/* the extension's own curl_getinfo calls are not counted */
var_dump(pp_calls($m, 'curl_getinfo'));
?>
--EXPECT--
string(1) "3"
string(1) "1"
string(1) "3"
string(1) "1"
bool(true)
string(1) "0"
bool(false)
bool(false)
int(0)
