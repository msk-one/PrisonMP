# Security

Please report vulnerabilities privately through GitHub's "Report a
vulnerability" on the PrisonMP repository, not in public issues. We answer
within a few days.

The security model, its trust assumptions and the known gaps are in
[docs/security.md](docs/security.md). Servers on a public address must use
`stock_rpc_policy=enforce` and either a join password or `open_server=1`,
which lets anyone join; the server refuses to start otherwise.
