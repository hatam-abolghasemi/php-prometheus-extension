<?php
/* A stand-in for a Composer package: its path matches the default exclude_paths. */
namespace Acme;

function helper(int $n): int
{
    $x = 0;
    for ($i = 0; $i < $n; $i++) {
        $x += $i;
    }
    return $x;
}

function each(array $items, callable $fn): array
{
    $out = [];
    foreach ($items as $item) {
        $out[] = $fn($item);
    }
    /* a closure defined inside the library */
    usort($out, function ($a, $b) { return $a <=> $b; });
    return $out;
}

class Client
{
    public function send(string $s): string
    {
        return json_encode(['body' => $s]);
    }
}
