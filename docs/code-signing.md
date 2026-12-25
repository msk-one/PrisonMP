# Code signing policy

Releases up to and including 0.1.2 are not code signed. PrisonMP is applying to
the SignPath Foundation for a certificate, and this is the policy for signed
releases.

Free code signing provided by [SignPath.io](https://about.signpath.io),
certificate by [SignPath Foundation](https://signpath.org).

## Who does what

| Role | What it means | Who |
|---|---|---|
| Authors | Can change the source code | [msk-one](https://github.com/msk-one) |
| Reviewers | Review every change from anyone else before it is merged | [msk-one](https://github.com/msk-one) |
| Approvers | Approve each signing request by hand | [msk-one](https://github.com/msk-one) |

Everyone with a role uses two-factor authentication on GitHub and SignPath.

## What gets signed

Only what is built from this repository:

- `PrisonMP Launcher.exe`
- `prisonmp_server.exe`
- `pops_api.dll`, the proxy that PrisonMP puts into the game folder
- `prisonmp_nui.exe`, the host for HTML pages
- `PrisonMP-Setup-<version>.exe` and the uninstaller inside it

The installer and the `-nui.zip` also carry the runtime of the
[Chromium Embedded Framework](https://github.com/chromiumembedded/cef) as its
project builds it (`libcef.dll` and the files next to it). PrisonMP does not
sign those files. See [third-party notices](../THIRD_PARTY_NOTICES.md).

## How a release is built

GitHub Actions builds each release on GitHub-hosted runners from the tagged
source, with the [build workflow](../.github/workflows/build.yml) in this
repository. No file built on someone's own PC is signed. Each signed file
carries the product name PrisonMP and the release's version, and every signing
request is approved by hand.

## Privacy

PrisonMP sends nothing anywhere unless you ask it to: by joining, hosting or
listing a server. [Privacy](privacy.md) says what goes where.

## Report a problem

If you think a signed PrisonMP file does something it should not, report it
privately as described in [SECURITY.md](../SECURITY.md), or write to
support@signpath.io.
