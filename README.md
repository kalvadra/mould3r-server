# Mould3r Compute Server

Runs Mould3r's heavy 3D simulations (meshing and mould filling) in their own program, so they can move off the PC you design on.

**Status: early.** Connections are encrypted, and only paired apps can send jobs, from this PC or others on its network.

## Build it (Windows)

You need Visual Studio 2026 with the C++ desktop workload and vcpkg, as for Mould3r.

```
git clone --recursive https://github.com/kalvadra/mould3r-server
```

`--recursive` also fetches the shared code in `core` ([mould3r-core](https://github.com/kalvadra/mould3r-core)). GitHub's "Download ZIP" leaves it out. If `core` is empty, run `git submodule update --init`.

Open `Mould3rServer.slnx`, choose **Release | x64** and build. The first build takes a while, because vcpkg builds wxWidgets and OpenSSL.

**For 3D meshing**, open the "x64 Native Tools Command Prompt for VS", run `core\third_party\m3tetmesh\build_windows.bat` once, then rebuild. Without it the server still builds and takes fill jobs. If you have already built the mesher for Mould3r, copy its `out` folder into `core\third_party\m3tetmesh` instead.

## Use it

Start `Mould3rServer.exe`. The server starts with it, at `127.0.0.1:42710`. **Run a test job** sends it a small sample fill and checks the answer.

**To use it from another PC**, tick **Other PCs on this network**. Windows then asks whether to allow the program on the network: allow it for private networks.

**To pair Mould3r with it**, choose **Compute server** under **Run on** in Mould3r's 3D Flow Analysis card, press **Choose server...** and pick it from the list. Then press **Pair an app** here and type the code in Mould3r. A code works once, for five minutes. Pairing lasts until you remove the app from the list, even if the PC's address changes.

**If it isn't in the list:**

- Type the address its window shows. The list only covers the network the PC is on, so a server on another subnet or over a VPN such as NetBird always needs its address.
- If the address doesn't answer either, look in Windows Security under **Firewall & network protection > Allow an app through firewall**. `Mould3rServer.exe` has to be ticked for the kind of network you are on. It uses TCP and UDP port 42710.

Don't forward its port to the internet. A VPN does the same job without exposing it.

Closing the window leaves the server running, with an icon near the clock: double-click it to come back, right-click it to stop or quit. The PC is kept awake while a job runs.

Settings, the log, the paired apps and job files are in `%LOCALAPPDATA%\Mould3rServer`. So is `identity.dat`, the server's private key, encrypted for your Windows user. Don't copy or share it. If you delete it, the server gets a new identity and every app has to pair again.

## How it works

The window (this repository) shows and steers a `JobServer` (`core/m3net`). Each job runs in its own worker process, which is this same program started with a different switch, so a crash or a cancelled job never takes the server down. What a client can ask for, and how pairing works, is described in [`core/docs/protocol.md`](https://github.com/kalvadra/mould3r-core/blob/main/docs/protocol.md).

## License

GPL-3.0, like Mould3r. See `LICENSE`, and `core/THIRD_PARTY_NOTICES.md` for the libraries used.
