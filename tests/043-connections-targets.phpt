--TEST--
connections: targets read from DSNs and arguments, never credentials; failed connects
--SKIPIF--
<?php if (!class_exists('PDO')) die('skip PDO'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.function_metrics=1
php_prometheus.listen=127.0.0.1:19844
--FILE--
<?php
require __DIR__ . '/pp.inc';
/* .invalid never resolves, and without the driver PDO fails before connecting:
 * an error either way, with the target read from the DSN */
$dsns = [
    'mysql:host=DB.invalid;port=3307;dbname=shop',
    'mysql:unix_socket=/run/mysqld/mysqld.sock;dbname=shop',
    'pgsql:host=pg.invalid port=6543 dbname=shop user=u password=secret',
    'sqlsrv:Server=tcp:ms.invalid,1444;Database=shop',
    'sqlite::memory:',
];
foreach ($dsns as $d) {
    try { new PDO($d, 'user', 'secret', [PDO::ATTR_PERSISTENT => false]); } catch (Throwable $e) {}
}
try { new PDO('mysql:host=p.invalid', 'user', 'secret', [PDO::ATTR_PERSISTENT => true]); } catch (Throwable $e) {}
$m = pp_scrape(19844);
/* slots are in hash order */
$lines = preg_grep('/^php_connections_opened_total\{/', explode("\n", $m));
sort($lines);
echo implode("\n", $lines), "\n";
var_dump(strpos($m, 'secret'), strpos($m, 'shop'), strpos($m, 'sqlite'));
?>
--EXPECT--
php_connections_opened_total{type="pdo",target="db.invalid:3307",persistent="false",status="error"} 1
php_connections_opened_total{type="pdo",target="ms.invalid:1444",persistent="false",status="error"} 1
php_connections_opened_total{type="pdo",target="p.invalid:3306",persistent="true",status="error"} 1
php_connections_opened_total{type="pdo",target="pg.invalid:6543",persistent="false",status="error"} 1
php_connections_opened_total{type="pdo",target="unix:/run/mysqld/mysqld.sock",persistent="false",status="error"} 1
bool(false)
bool(false)
bool(false)
