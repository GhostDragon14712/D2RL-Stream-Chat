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

## License

MIT. See [LICENSE](LICENSE).
