--TEST--
entrypoint_connections: connects and curl transfers by the entrypoint that made them, "" outside any; per-target series unchanged
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19859
php_prometheus.flush_interval=0
php_prometheus.entrypoint_callers="Kernel::handleRaw"
php_prometheus.entrypoint_connections=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
$srv = stream_socket_server('tcp://127.0.0.1:19860');
class Controller {
    public function twice() { $a = stream_socket_client('tcp://127.0.0.1:19860'); $b = stream_socket_client('tcp://127.0.0.1:19860'); return 1; }
    public function once() { $a = stream_socket_client('tcp://127.0.0.1:19860'); return 1; }
    public function fetch() {
        if (!function_exists('curl_init')) { return 0; }
        $h = curl_init('http://127.0.0.1:19859/healthz');
        curl_setopt($h, CURLOPT_RETURNTRANSFER, true);
        curl_exec($h);
        return 1;
    }
}
class Kernel { public function handleRaw($c) { return call_user_func_array($c, []); } }
$k = new Kernel; $ctl = new Controller;
pp_scrape(19859);                                   /* the listener is up */
$k->handleRaw([$ctl, 'twice']);
$k->handleRaw([$ctl, 'once']);
$outside = stream_socket_client('tcp://127.0.0.1:19860');
$curl = $k->handleRaw([$ctl, 'fetch']);
$m = pp_scrape(19859);
$ep = function ($e) use ($m) {
    return pp_value($m, "php_entrypoint_connections_opened_total{entrypoint=\"$e\",type=\"socket\",target=\"127.0.0.1:19860\",persistent=\"false\",status=\"ok\"}");
};
var_dump($ep('Controller::twice'), $ep('Controller::once'), $ep(''));
var_dump(pp_value($m, 'php_connections_opened_total{type="socket",target="127.0.0.1:19860",persistent="false",status="ok"}'));
var_dump((float) pp_value($m, 'php_entrypoint_connection_connect_seconds_total{entrypoint="Controller::twice",type="socket"') > 0);
var_dump(!$curl || pp_value($m, 'php_entrypoint_http_client_requests_total{entrypoint="Controller::fetch",target="http://127.0.0.1:19859",connection="new"}') === '1');
/* pair slots are not target series */
var_dump(strpos($m, 'target="127.0.0.1:19860\x1f') === false && strpos($m, "Controller::twice\",persistent") === false);
?>
--EXPECT--
string(1) "2"
string(1) "1"
string(1) "1"
string(1) "4"
bool(true)
bool(true)
bool(true)
