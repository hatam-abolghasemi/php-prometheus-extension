<?php
/* A CPU-bound request: 5,000 calls of one small application function, the
   case where workers on several cores add to the same function's counters. */
function hot_fn(int $i) { static $n = 0; $n += $i; return $n; }
for ($i = 0; $i < 5000; $i++) {
    hot_fn($i);
}
echo 'ok';
