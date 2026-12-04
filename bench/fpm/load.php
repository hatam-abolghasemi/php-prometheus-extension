<?php
/* FastCGI load client: php load.php <socket> <script> <requests>. Prints each
   request's latency in ns, one per line. */
list(, $sock, $script, $n) = $argv;
function rec(int $type, string $body): string {
    $pad = (8 - strlen($body) % 8) % 8;
    return pack('CCnnCC', 1, $type, 1, strlen($body), $pad, 0) . $body . str_repeat("\0", $pad);
}
function nv(string $k, string $v): string { return chr(strlen($k)) . chr(strlen($v)) . $k . $v; }
$params = nv('SCRIPT_FILENAME', $script) . nv('REQUEST_METHOD', 'GET') . nv('SERVER_PROTOCOL', 'HTTP/1.1');
$req = rec(1, pack('nCx5', 1, 0)) . rec(4, $params) . rec(4, '') . rec(5, '');
$out = '';
for ($i = 0; $i < (int) $n; $i++) {
    $t0 = hrtime(true);
    $s = stream_socket_client("unix://$sock", $errno, $err, 5) or exit("connect: $err\n");
    fwrite($s, $req);
    while (($h = fread($s, 8)) !== false && strlen($h) === 8) {
        $r = unpack('Cv/Ct/nid/nlen/Cpad/Cres', $h);
        if ($r['len'] + $r['pad']) { stream_get_contents($s, $r['len'] + $r['pad']); }
        if ($r['t'] === 3) { break; }
    }
    fclose($s);
    $out .= (hrtime(true) - $t0) . "\n";
}
echo $out;
