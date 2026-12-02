# D2R Stream Chat

Twitch and YouTube live chat inside Diablo II: Resurrected's in-game chat, as a
D2RLoader plugin.

## Requirements

- Diablo II: Resurrected
- D2RLoader 1.4.0 or newer (plugin ABI 5)

## Install

The zip contains a `plugins/` folder and a `config/` folder.

1. Copy `plugins/d2rl-streamchat.dll` into the loader's plugin folder:
   - globally: `<D2RLoader>/d2rloader/plugins/`
   - for one mod only: `mods/<Mod>/d2rloader/plugins/`
2. Copy `config/d2rl-streamchat.toml` into the same place's `d2rloader/config/`
   folder. The loader writes a default config on first run if the file is
   missing.
3. Start the game and check the loader log for
   `D2R Stream Chat v1.3.0 loaded successfully!`

## Configure

Edit `d2rl-streamchat.toml`:

```toml
[twitch]
channel = "your_channel"   # without the leading #
oauth = ""                 # optional; required to send with /tr

[youtube]
target = "@channel"        # a channel currently live
```

Chat is read-only until `oauth` is set. `/tr` reports that it cannot send when
there is no token.

## Use

- Chat lines appear in game with `[Twitch]` and `[YouTube]` prefixes.
- `/tr <message>` sends a Twitch reply and shows it in chat.

## Build from source

```bash
cmake -S . -B build -A x64
cmake --build build --config Release
```

The build fetches the pinned PluginSDK (0.4.0, ABI 5) unless a sibling
`PluginSDK` checkout exists next to the repository. The release folder and zip
land in `build/release/`.

## Releases

Tagging `v<version>` (`git tag v1.3.1 && git push origin v1.3.1`) runs
`.github/workflows/release.yml`, which:

1. builds the DLL in Release on a GitHub-hosted Windows runner;
2. signs it through [SignPath Foundation](https://signpath.org/) when the
   SignPath variables and secret below are configured;
3. writes `SHA256SUMS.txt` and publishes the zip with its SHA-256 and a
   VirusTotal link in the release notes;
4. attests build provenance, so a download can be tied to this repository and
   commit:

   ```bash
   gh attestation verify D2RL-StreamChat.<version>.zip --repo GhostDragon14712/D2RL-Stream-Chat
   ```

The tag must match `project(D2RLStreamChat VERSION ...)` in `CMakeLists.txt`;
the workflow refuses a mismatch instead of publishing the wrong version.

### Signing setup (SignPath, free for open source)

Apply at <https://signpath.io/product/open-source>. The certificate is issued to
SignPath Foundation, so Windows shows that publisher name rather than this
account. After acceptance, create in SignPath:

- a project for this repository, with a `release-signing` policy;
- an artifact configuration whose root is a `<pe-file>` with path
  `d2rl-streamchat.dll`.

Then set these in the repository settings:

| Kind | Name | Value |
| --- | --- | --- |
| Variable | `SIGNPATH_ORGANIZATION_ID` | SignPath organization id |
| Variable | `SIGNPATH_PROJECT_SLUG` | project slug; also the on/off switch |
| Variable | `SIGNPATH_POLICY_SLUG` | optional, defaults to `release-signing` |
| Variable | `SIGNPATH_ARTIFACT_CONFIG_SLUG` | optional, defaults to `dll` |
| Secret | `SIGNPATH_API_TOKEN` | token for a SignPath submitter |
| Secret | `VT_API_KEY` | optional; without it the notes still link the hash |

Until `SIGNPATH_PROJECT_SLUG` is set, releases are still built, attested and
published, just unsigned.

### Local release build (self-signed, testing only)

```powershell
./scripts/release.ps1          # Release build, signed with CN=GhostDragon14712
./scripts/release.ps1 -NoSign  # Release build without signing
```

The first run creates a self-signed code-signing certificate in
`Cert:\CurrentUser\My` (no `.pfx` is written) and exports the public
certificate to `build/self-sign/d2rl-streamchat-selfsigned.cer`. A self-signed
signature is **not trusted on other machines**: Windows still shows "Unknown
publisher" there. It exists to test the signing path and verify your own
builds; trusted signing is the CI SignPath path above.

## License

MIT. See [LICENSE](LICENSE).
