<?php
/* Minimal FastCGI client: php fcgi.php <socket> <script> [count] [query]. Prints the last body. */
list(, $sock, $script) = $argv;
$count = (int) ($argv[3] ?? 1);
$query = $argv[4] ?? '';
function rec(int $type, string $body): string {
    $pad = (8 - strlen($body) % 8) % 8;
    return pack('CCnnCC', 1, $type, 1, strlen($body), $pad, 0) . $body . str_repeat("\0", $pad);
}
function nv(string $k, string $v): string {
    $l = function ($s) { return strlen($s) < 128 ? chr(strlen($s)) : pack('N', strlen($s) | 0x80000000); };
    return $l($k) . $l($v) . $k . $v;
}
$params = '';
foreach (['SCRIPT_FILENAME' => $script, 'REQUEST_METHOD' => 'GET', 'SERVER_PROTOCOL' => 'HTTP/1.1', 'QUERY_STRING' => $query] as $k => $v) {
    $params .= nv($k, $v);
}
$body = '';
for ($i = 0; $i < $count; $i++) {
    $s = stream_socket_client("unix://$sock", $errno, $err, 5) or exit("connect: $err\n");
    fwrite($s, rec(1, pack('nCx5', 1, 0)) . rec(4, $params) . rec(4, '') . rec(5, ''));
    $body = '';
    while (($h = fread($s, 8)) !== false && strlen($h) === 8) {
        $r = unpack('Cv/Ct/nid/nlen/Cpad/Cres', $h);
        $data = $r['len'] ? stream_get_contents($s, $r['len']) : '';
        if ($r['pad']) { fread($s, $r['pad']); }
        if ($r['t'] === 6) { $body .= $data; }
        if ($r['t'] === 3) { break; }
    }
    fclose($s);
}
echo substr($body, strpos($body, "\r\n\r\n") + 4), "\n";
