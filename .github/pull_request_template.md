<!-- Open an issue first for a larger change, so we agree on the approach. -->

## What and why

<!-- What changes, and the problem it solves. -->

## Checklist

- [ ] `NO_INTERACTION=1 make test` passes, with the extensions the tests need loaded (CONTRIBUTING.md)
- [ ] A new behaviour is a `php_prometheus.*` setting, documented in README Settings and CHANGELOG
- [ ] Nothing the README's [Stability](../README.md#stability) section keeps changes: no renamed or removed metric, label or setting, no changed default
- [ ] A change to the hot path is measured before and after with `bench/run.sh` (numbers below)
- [ ] New source or test files are in `package.xml`

<!-- Benchmark numbers, if the hot path changed. -->
