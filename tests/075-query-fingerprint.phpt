--TEST--
query_fingerprint: a query_id per normalized statement and php_client_query_info with its text, never a value; a full store gives query_id="other"
--SKIPIF--
<?php if (!extension_loaded('pdo_sqlite')) die('skip pdo_sqlite not available'); ?>
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19876
php_prometheus.queries=1
php_prometheus.query_fingerprint=1
php_prometheus.max_queries=16
--FILE--
<?php
namespace App;
require __DIR__ . '/pp.inc';
class Repo {
    public $db;
    public function find($id) { return $this->db->query("SELECT id, name FROM users WHERE id = $id AND name <> 'secret-bob' -- why\n LIMIT 10")->fetchAll(); }
    public function many(array $ids) { return $this->db->query('SELECT * FROM users WHERE id IN (' . implode(',', $ids) . ')')->fetchAll(); }
    public function add(array $rows) { $v = []; foreach ($rows as $r) { $v[] = "($r, 'n$r', 1.5e3)"; } $this->db->exec('INSERT INTO users (id, name, score) VALUES ' . implode(', ', $v)); }
    public function rename() { $s = $this->db->prepare('UPDATE users SET name = :name WHERE id = :id'); $s->execute([':name' => 'x', ':id' => 1]); $s->execute([':name' => 'y', ':id' => 2]); }
    public function shapes($i) { return $this->db->query("SELECT score FROM users WHERE id = 1 ORDER BY c$i")->fetchAll(); }
}
$r = new Repo;
$r->db = new \PDO('sqlite::memory:');
$r->db->exec('CREATE TABLE users (id INTEGER, name TEXT, score REAL, c0, c1, c2, c3, c4, c5, c6, c7, c8, c9, c10, c11, c12, c13, c14, c15)');
$r->add([1, 2, 3]); $r->add([4]);                   /* rows collapse: one statement */
$r->find(1); $r->find(2);                           /* values differ: one statement */
$r->many([1, 2]); $r->many([1, 2, 3, 4]);           /* lists of any length: one statement */
$r->rename();                                       /* named placeholders: ? */
/* double-quoted text is a value (MySQL); some SQLite builds reject it, the
 * statement is counted either way */
try { $r->db->exec('UPDATE users SET score = "secret-carol" WHERE id = 9'); } catch (\PDOException $e) {}
$m = \pp_scrape(19876);
$info = [];
preg_match_all('/^php_client_query_info\{query_id="([0-9a-f]{12})",statement="(.*)"\} 1$/m', $m, $mm, PREG_SET_ORDER);
foreach ($mm as $x) { $info[$x[2]] = $x[1]; }
foreach (['INSERT INTO users (id, name, score) VALUES (?)', 'SELECT id, name FROM users WHERE id = ? AND name <> ? LIMIT ?',
        'SELECT * FROM users WHERE id IN (?)', 'UPDATE users SET name = ? WHERE id = ?'] as $st) {
    $id = isset($info[$st]) ? $info[$st] : 'none';
    echo $st, ' => ', \pp_value($m, "php_client_operations_total{query_id=\"$id\",status=\"ok\"}"), "\n";
}
var_dump(strpos($m, 'secret-bob') === false && strpos($m, 'secret-carol') === false && strpos($m, 'n4') === false
    && strpos($m, 'why') === false && strpos($m, 'statement="UPDATE users SET score = ? WHERE id = ?"') !== false);
/* 16 statements fit; the rest count with query_id="other" (here in the all-"other"
 * slot: the query slots, max_queries too, fill at the same time), with no info */
for ($i = 0; $i < 16; $i++) { $r->shapes($i); }
$m = \pp_scrape(19876);
var_dump(\pp_value($m, 'php_client_operations_total{query_id="other",status="ok"}') > 0);
var_dump(substr_count($m, 'php_client_query_info{') <= 16, strpos($m, 'query_id="other",statement') === false);
?>
--EXPECT--
INSERT INTO users (id, name, score) VALUES (?) => 2
SELECT id, name FROM users WHERE id = ? AND name <> ? LIMIT ? => 2
SELECT * FROM users WHERE id IN (?) => 2
UPDATE users SET name = ? WHERE id = ? => 2
bool(true)
bool(true)
bool(true)
bool(true)
