# Security

Please report vulnerabilities privately through GitHub's "Report a
vulnerability" on the PrisonMP repository, not in public issues. We answer
within a few days.

The security model, its trust assumptions and the known gaps are in
[docs/security.md](docs/security.md). Servers on a public address must use
a join password, a host key and `stock_rpc_policy=enforce`; the server
refuses to start otherwise.
