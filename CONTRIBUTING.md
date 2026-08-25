# Contributing to MyTube

Thanks for helping improve MyTube.

## Development setup

Install the prerequisites listed in the README, then run:

```sh
make bootstrap
make build
make test
```

`make bootstrap` is diagnostic unless `INSTALL_SYSTEM_DEPS=1` is explicitly set.

## Testing changes

Run `make test` before opening a pull request. For focused work, use the component commands documented in the README, then run the full suite before submitting.

## Pull requests

Keep changes focused, explain user-visible behavior and trade-offs, add or update tests for behavior changes, and update documentation when commands or requirements change.

Do not commit media libraries, generated build output, local configuration, credentials, private keys, access tokens, or machine-specific paths.

## Reporting issues

Include the operating system, relevant tool versions, the command that failed, expected behavior, and a minimal sanitized error log. Remove media names, home-directory paths, credentials, and other personal data before posting.
