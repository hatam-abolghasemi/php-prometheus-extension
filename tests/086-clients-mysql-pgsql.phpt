--TEST--
clients: MySQL (PDO, mysqli) and PostgreSQL (pgsql, PDO) errors by SQLSTATE: a lock wait timeout, a constraint, a missing table, a statement timeout; pgsql prepared statements
--SKIPIF--
<?php
if (!getenv('PP_MYSQL_HOST') || !getenv('PP_PGSQL_HOST')) die('skip PP_MYSQL_HOST and PP_PGSQL_HOST are not set');
/* MySQL 8's authentication needs 7.4; pgsql's failure messages need its connection object (8.1) */
if (PHP_VERSION_ID < 80100) die('skip PHP 8.1 or newer');
foreach (['pdo_mysql', 'mysqli', 'pgsql', 'pdo_pgsql'] as $e) { if (!extension_loaded($e)) die("skip $e not available"); }
?>
--INI--
php_prometheus.enable=1
php_prometheus.flush_interval=0
php_prometheus.listen=127.0.0.1:19899
php_prometheus.queries=1
--FILE--
<?php
namespace App;
require __DIR__ . '/pp.inc';
/* root / pw, database app (MySQL); postgres / pw (PostgreSQL) */
class My {
    public function run($h) {
        $o = [\PDO::ATTR_ERRMODE => \PDO::ERRMODE_EXCEPTION];
        $a = new \PDO("mysql:host=$h;dbname=app", 'root', 'pw', $o);
        $b = new \PDO("mysql:host=$h;dbname=app", 'root', 'pw', $o);
        $a->exec('DROP TABLE IF EXISTS pp086'); $a->exec('CREATE TABLE pp086 (id INT PRIMARY KEY, v INT) ENGINE=InnoDB');
        $a->exec('INSERT INTO pp086 VALUES (1, 0)');
        $b->exec('SET SESSION innodb_lock_wait_timeout = 1');
        $a->beginTransaction(); $a->exec('UPDATE pp086 SET v = 1 WHERE id = 1');
        try { $b->exec('UPDATE pp086 SET v = 2 WHERE id = 1'); } catch (\PDOException $e) {}
        $a->commit();
        $m = new \mysqli($h, 'root', 'pw', 'app');
        try { $m->query('INSERT INTO pp086 VALUES (1, 1)'); } catch (\mysqli_sql_exception $e) {}
        try { $m->query('SELECT * FROM pp086_missing'); } catch (\mysqli_sql_exception $e) {}
        $a->exec('DROP TABLE pp086');
    }
}
class Pg {
    public function run($h) {
        $c = pg_connect("host=$h user=postgres password=pw");
        pg_query($c, 'DROP TABLE IF EXISTS pp086'); pg_query($c, 'CREATE TABLE pp086 (id int PRIMARY KEY)');
        pg_query_params($c, 'INSERT INTO pp086 VALUES ($1)', [1]);
        pg_prepare($c, 'find', 'SELECT * FROM pp086 WHERE id = $1');
        pg_execute($c, 'find', [1]); pg_execute($c, 'find', [2]);
        @pg_query($c, 'INSERT INTO pp086 VALUES (1)');
        $p = new \PDO("pgsql:host=$h;user=postgres;password=pw", null, null, [\PDO::ATTR_ERRMODE => \PDO::ERRMODE_EXCEPTION]);
        $p->exec('SET statement_timeout = 50');
        try { $p->query('SELECT pg_sleep(1)'); } catch (\PDOException $e) {}
        pg_query($c, 'DROP TABLE pp086');
    }
}
$mh = getenv('PP_MYSQL_HOST'); $ph = getenv('PP_PGSQL_HOST');
(new My)->run($mh); (new Pg)->run($ph);
$m = \pp_scrape(19899);
$e = function ($labels) use ($m) { return \pp_total($m, 'php_client_errors_total{' . $labels . '}'); };
var_dump($e('type="pdo",operation="update",resource="pp086",error="lock_timeout"'));
var_dump($e('type="mysqli",operation="insert",error="constraint"'), $e('type="mysqli",operation="select",resource="pp086_missing",error="syntax_or_access"'));
var_dump($e('type="pgsql",operation="insert",resource="pp086",error="constraint"'), $e('type="pdo",operation="select",error="timeout"'));
var_dump(\pp_total($m, 'php_client_operations_total{type="pgsql",operation="select",resource="pp086",caller="App\\\\Pg::run"}'));
var_dump(\pp_total($m, 'php_client_operations_total{type="pdo",operation="transaction",resource="commit",caller="App\\\\My::run"}'));
?>
--EXPECT--
float(1)
float(1)
float(1)
float(1)
float(1)
float(2)
float(1)
