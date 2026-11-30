<?php
/* Call-heavy workload: each iteration makes 3 user calls and 1 internal call
   (abs(), which has no category: functions=app doesn't observe it). */
function leaf_fn(int $i) { static $n = 0; $n += $i; return $n; }
function parent_fn(int $i) { return leaf_fn($i) + leaf_fn($i + 1) + abs($i); }

$iterations = (int) ($argv[1] ?? 1000000);
$t0 = hrtime(true);
for ($i = 0; $i < $iterations; $i++) {
    parent_fn($i);
}
$ns = hrtime(true) - $t0;
preg_match('/VmRSS:\s+(\d+)/', file_get_contents('/proc/self/status'), $m);
echo json_encode(['ns' => $ns, 'calls' => $iterations * 4, 'rss_kb' => (int) $m[1]]), "\n";
