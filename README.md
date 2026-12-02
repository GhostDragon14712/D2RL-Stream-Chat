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
   `D2R Stream Chat v1.3.1 loaded successfully!`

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
2. signs it with this project's own certificate, `CN=GhostDragon14712`;
3. writes `SHA256SUMS.txt` and publishes the zip with its SHA-256, a
   VirusTotal link and the public certificate in the release notes;
4. attests build provenance, so a download can be tied to this repository and
   commit:

   ```bash
   gh attestation verify D2RL-StreamChat.<version>.zip --repo GhostDragon14712/D2RL-Stream-Chat
   ```

The tag must match `project(D2RLStreamChat VERSION ...)` in `CMakeLists.txt`;
the workflow refuses a mismatch instead of publishing the wrong version.

### Signing

The DLL is signed with a self-signed certificate whose subject is
`CN=GhostDragon14712`. Windows shows "Unknown publisher" for such a signature,
so it is not a trust claim and nothing here pretends otherwise. What it does
give you is a way to tell my build from a repackaged one: the signer, its
thumbprint and the SHA-256 are published with every release, and the public
certificate is attached to it as `d2rl-streamchat-selfsigned.cer`.

To check a download:

```powershell
Get-FileHash .\D2RL-StreamChat.<version>.zip -Algorithm SHA256   # matches the release notes
Get-AuthenticodeSignature .\d2rl-streamchat.dll | Format-List     # signer + thumbprint
gh attestation verify D2RL-StreamChat.<version>.zip --repo GhostDragon14712/D2RL-Stream-Chat
```

### Signing setup (one time)

The workflow signs with a `.pfx` holding that certificate and its private key,
kept as repository secrets and never written into the repository:

| Kind | Name | Value |
| --- | --- | --- |
| Secret | `D2RL_SIGN_PFX` | base64 of the `.pfx` with the `CN=GhostDragon14712` code-signing key |
| Secret | `D2RL_SIGN_PFX_PASSWORD` | password protecting that `.pfx` |
| Secret | `VT_API_KEY` | optional; without it the notes still link the hash |

Without `D2RL_SIGN_PFX` the release still builds, is attested and is published,
just unsigned. To re-create the secret from the certificate in
`Cert:\CurrentUser\My`:

```powershell
$cert = Get-ChildItem Cert:\CurrentUser\My -CodeSigningCert |
    Where-Object Subject -eq 'CN=GhostDragon14712' | Select-Object -First 1
$password = Read-Host -AsSecureString 'PFX password'
$pfx = Join-Path $env:TEMP 'd2rl-signing.pfx'
Export-PfxCertificate -Cert $cert -FilePath $pfx -Password $password
[Convert]::ToBase64String([IO.File]::ReadAllBytes($pfx)) |
    gh secret set D2RL_SIGN_PFX -R GhostDragon14712/D2RL-Stream-Chat
Remove-Item $pfx
```

### Optional: a publicly trusted signature

The workflow also supports [SignPath Foundation](https://signpath.org/) for a
certificate Windows already trusts. It is used only when `D2RL_SIGN_PFX` is
absent and the SignPath variables are set (`SIGNPATH_ORGANIZATION_ID`,
`SIGNPATH_PROJECT_SLUG`, optionally `SIGNPATH_POLICY_SLUG` and
`SIGNPATH_ARTIFACT_CONFIG_SLUG`, secret `SIGNPATH_API_TOKEN`); SignPath publishes
under its own certificate holder name, not this account.

### Local release build (self-signed, testing only)

```powershell
./scripts/release.ps1          # Release build, signed with CN=GhostDragon14712
./scripts/release.ps1 -NoSign  # Release build without signing
```

The first run creates a self-signed code-signing certificate in
`Cert:\CurrentUser\My` (no `.pfx` is written) and exports the public
certificate to `build/self-sign/d2rl-streamchat-selfsigned.cer`. A self-signed
signature is **not trusted on other machines**: Windows still shows "Unknown
publisher" there. CI signs with the same certificate, so a local build and a
release carry the same signer and thumbprint.

## License

MIT. See [LICENSE](LICENSE).
