# Notes for coding agents

You are changing a PHP extension in C that runs inside every PHP process of
the applications that load it. Read [docs/maintainers/](docs/maintainers/README.md)
before you change code: the [rules](docs/maintainers/rules.md) are not
optional, and the [checklists](docs/maintainers/changing.md) list what a
change touches besides the code.

## Before you write code

- Say what changes for users, and flag any behaviour change outside the task
  before you make it, not after.
- No framework, SAPI or process manager in the code; differences are
  php.ini presets ([the one rule](docs/design.md#1-goal-and-the-one-rule)).
- Nothing new on the hot path that allocates, locks or makes a syscall.
- Pay as you go: memory is allocated when its feature is used, and sized by
  use. Measure with `bench/memory.sh` and `bench/run.sh` before and after.
- No setting is ever removed; every setting has a default; an invalid value
  warns and falls back. With `type` unset, nothing new turns on.

## While you work

- Build with `-Wall -Wextra -Werror`. Each source file includes the system
  headers it uses itself.
- Run the suite in four modes (without opcache, with opcache, with the JIT,
  with `function_hook = execute`), loading the extensions the tests need
  (pdo, pdo_sqlite, redis, posix, sockets): see
  [changing.md](docs/maintainers/changing.md#a-new-test).
- Before a release: the CI build in `php:7.0-cli-alpine` and the newest
  8.x image, and `tests/integration/fpm.sh` under php-fpm.
- New tests: the next number, a listener port no other test uses, PHP 7.0
  syntax, added to `package.xml`.
- Comments say why, never history. Docs describe the code as it is, with
  one place per fact; numbers are measured or marked as estimates.

## Commits and releases

- Conventional, one-line subjects (`feat:`, `fix:`, `perf:`, `refactor:`,
  `docs:`, `test:`, `chore(release): X.Y.Z` last). No bodies, no co-author
  trailers: the reasoning goes in the CHANGELOG.
- Commit to `main`. Never push, tag or publish on the maintainer's behalf.
- Nothing about any company, host or internal system in this public
  repository.
