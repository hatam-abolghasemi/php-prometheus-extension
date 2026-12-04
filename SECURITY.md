# Security policy

Please report vulnerabilities privately through [GitHub security advisories](https://github.com/hatam-abolghasemi/php-prometheus-extension/security/advisories/new), not public issues. You'll get a reply within a week.

Fixes go into the latest 1.x release; there is no other supported line.

The extension runs inside every PHP process and serves metrics from a separate listener process; see the threat analysis in [docs/design.md](docs/design.md#8-failure-and-threat-analysis) for what it defends against and how.
