--TEST--
query_fingerprint: values in arrays, dollar-quoted strings and strings with a backslash before a quote never reach /metrics
--SKIPIF--
<?php if (!extension_loaded('pdo_sqlite')) die('skip pdo_sqlite not available'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19940
php_prometheus.queries=1
php_prometheus.query_fingerprint=1
--FILE--
<?php
require __DIR__ . '/pp.inc';
class Repo {
    public $db;
    /* most are not SQLite's SQL: counted all the same */
    public function run($sql) { try { $this->db->query($sql); } catch (PDOException $e) {} }
}
$r = new Repo;
$r->db = new PDO('sqlite::memory:');
$r->db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_SILENT);
foreach (["SELECT a FROM t1 WHERE a = ARRAY['secret', 'b'] AND c[1] = 'x'",
        'SELECT a FROM t2 WHERE a = $$secret$$ AND b = $q$ it\'s secret $q$ AND c = $1',
        "SELECT a FROM t3 WHERE a = 'C:\\' AND b = 'secret'",
        "SELECT a FROM t4 WHERE a = 'it\\'s secret' AND b = 'x'",
        "SELECT a FROM t5 WHERE a = 'it\\'s bob\\'s secret' AND b = 'secret'",
        "SELECT [my col] FROM [t6] WHERE a = 'secret'"] as $sql) {
    $r->run($sql);
}
$m = pp_scrape(19940);
preg_match_all('/^php_client_query_info\{.*statement="(.*)"\} 1$/m', $m, $mm);
sort($mm[1]);
echo implode("\n", $mm[1]), "\n";
var_dump(strpos($m, 'secret'), strpos($m, 'bob'));
?>
--EXPECT--
SELECT [my col] FROM [t6] WHERE a = ?
SELECT a FROM t1 WHERE a = ARRAY[?] AND c[?] = ?
SELECT a FROM t2 WHERE a = ? AND b = ? AND c = ?
SELECT a FROM t3 WHERE a = ? AND b = ?
SELECT a FROM t4 WHERE a = ? AND b = ?
SELECT a FROM t5 WHERE a = ?
bool(false)
bool(false)
