--TEST--
HTTP: paths, methods and the bearer token
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19817
php_prometheus.auth_token_file={PWD}/017-token.txt
--FILE--
<?php
require __DIR__ . '/pp.inc';
pp_scrape(19817, '/healthz', [], $s); var_dump($s);
pp_scrape(19817, '/metrics', [], $s); var_dump($s);
pp_scrape(19817, '/metrics', ['Authorization: Bearer wrong'], $s); var_dump($s);
$m = pp_scrape(19817, '/metrics', ['Authorization: Bearer s3cret'], $s); var_dump($s, str_contains($m, 'php_prometheus_info'));
pp_scrape(19817, '/nope', [], $s); var_dump($s);
var_dump(ini_get('php_prometheus.auth_token_file') !== false);
?>
--EXPECT--
int(200)
int(401)
int(401)
int(200)
bool(true)
int(404)
bool(true)
