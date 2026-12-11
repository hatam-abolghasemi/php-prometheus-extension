<!-- Open an issue first for a larger change, so we agree on the approach.
     docs/maintainers/ has the rules and the checklist for each kind of change. -->

## What and why

<!-- What changes, and the problem it solves. -->

## Checklist

- [ ] `NO_INTERACTION=1 make test` passes without opcache, with opcache, with the JIT and with `function_hook=execute` (docs/maintainers/changing.md)
- [ ] A new behaviour is a `php_prometheus.*` setting, documented in docs/configuration.md and CHANGELOG
- [ ] Nothing [docs/stability.md](../docs/stability.md) keeps changes: no renamed or removed metric, label or setting, no changed default
- [ ] A change to the hot path is measured before and after with `bench/run.sh`, and one that allocates with `bench/memory.sh` (numbers below)
- [ ] New source or test files are in `package.xml`

<!-- Benchmark numbers, if the hot path or memory changed. -->
