<?php
/* N client operations without a server: SQLite queries through PDO (an
 * extension's method) and commands through a Predis stand-in (a library's
 * method under vendor/), what the operation hooks add to each. */
$n = (int) ($argv[1] ?? 100000);
$GLOBALS['pp_bench'] = true; /* the stand-in's 1 ms latency off */
require __DIR__ . '/../tests/fixtures/vendor/clients/stubs.php';
$db = new PDO('sqlite::memory:');
$db->exec('CREATE TABLE t (id INTEGER)');
$t = hrtime(true);
for ($i = 0; $i < $n; $i++) {
    $db->query('SELECT id FROM t WHERE id = 1');
}
$sql = hrtime(true) - $t;
$r = new Predis\Client();
$t = hrtime(true);
for ($i = 0; $i < $n; $i++) {
    $r->get('k');
}
$redis = hrtime(true) - $t;
echo json_encode(['sql_ns' => $sql, 'predis_ns' => $redis]), "\n";
