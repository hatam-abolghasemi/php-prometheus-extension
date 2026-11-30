<?php
/* FrankenPHP worker mode: one long-running script serves many requests. */
function handle() { static $n = 0; return ++$n; }
while (frankenphp_handle_request(function () { handle(); echo json_encode(['ok' => true]); })) {
    gc_collect_cycles();
}
