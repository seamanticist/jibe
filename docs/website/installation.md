---
title: Installation
description: Install jibe in one line, or via your distro's package manager.
nav_section: Getting Started
nav_order: 30
slug: installation
---

Most people only need the first line below. Run it again later to update.

## One-line install (recommended)

Linux and macOS:

```bash
{{installOneLiner}}
```

Windows (PowerShell):

```powershell
{{installOneLinerWindows}}
```

That's it. Next: [Quick Start](/docs/quick-start).

It picks the right build for your machine, checks its SHA256, and installs to `~/.local/bin` (or `/usr/local/bin` as root; on Windows, `%LOCALAPPDATA%\jibe`, added to your `PATH`).

## Prefer a package manager?

| System | Command |
|---|---|
| macOS / Linux (Homebrew) | `brew tap 1ay1/tap && brew install jibe` |
| Windows | `winget install jibe` |
| Arch | `yay -S jibe-bin` |
| Debian / Ubuntu, Fedora, openSUSE | `.deb` / `.rpm`, [below](#debian--ubuntu) |

Everything else (Nix, Snap, Gentoo, Termux, the MSI, raw binaries) is further down.

## Debian / Ubuntu

```bash
curl -fsSLO https://github.com/seamanticist/jibe/releases/latest/download/jibe_{{version}}_amd64.deb
sudo dpkg -i jibe_{{version}}_amd64.deb       # or jibe_{{version}}_arm64.deb
```

Update: `dpkg -i` the new release's `.deb`.

## Fedora / RHEL / openSUSE

```bash
# Fedora / RHEL / CentOS
sudo dnf install https://github.com/seamanticist/jibe/releases/latest/download/jibe-{{version}}-1.x86_64.rpm

# openSUSE
sudo zypper install https://github.com/seamanticist/jibe/releases/latest/download/jibe-{{version}}-1.x86_64.rpm

# or upgrade an existing install:
sudo rpm -Uvh https://github.com/seamanticist/jibe/releases/latest/download/jibe-{{version}}-1.x86_64.rpm
```

`-U` is upgrade; works for the first install too. Use `jibe-{{version}}-1.aarch64.rpm` on ARM.

## Arch Linux

```bash
yay -S jibe-bin       # or paru, pikaur, etc.
yay -Syu jibe-bin     # update
```

Or install the release-page `.pkg.tar.zst` with `sudo pacman -U`.

## Alpine

No `.apk` is published yet — use the install script or the static binary:

```bash
curl -fsSL https://xibe.ai/install.sh | sh
```

## Nix · Snap · Gentoo

Pinned manifests for these are attached to every release. Grab the one for your channel from the [latest release page]({{releasesLatest}}):

```bash
nix-env -iA jibe      # Nix (attached manifest)
snap install jibe     # Snap
emerge jibe           # Gentoo
```

## macOS

The one-line installer above ships prebuilt binaries for both Apple Silicon (`arm64`) and Intel (`x86_64`) and strips the Gatekeeper quarantine flag for you, so it just runs:

```bash
{{installOneLiner}}
```

Homebrew (macOS & Linux):

```bash
brew tap 1ay1/tap
brew install jibe
brew upgrade jibe     # update
```

## Windows

The fastest way — one line in PowerShell:

```bash
{{installOneLinerWindows}}
```

Downloads `jibe.exe`, verifies its SHA256, installs to `%LOCALAPPDATA%\jibe`, and adds it to your user `PATH`. Or use a package manager (no SmartScreen prompt) — both install **per-user, with no admin/UAC prompt**:

```bash
winget install jibe
# or
scoop bucket add 1ay1 https://github.com/1ay1/scoop-bucket
scoop install jibe
```

Prefer the MSI? Download `jibe-windows-x86_64.msi` from the [latest release](https://github.com/seamanticist/jibe/releases/latest) and double-click it — it installs **just for you** (`%LOCALAPPDATA%\Programs\jibe`), edits only your user `PATH`, and needs **no administrator rights**.

Portable single `.exe` (no installer): `curl -L https://github.com/seamanticist/jibe/releases/latest/download/jibe-windows-x86_64.exe -o jibe.exe`

## Termux / Android

jibe builds natively on Termux against its Bionic/libc++ toolchain — no root, no proot. The install script detects Termux and installs into `$PREFIX/bin`, which is on your default `PATH`:

```bash
pkg install git cmake clang openssl libnghttp2
curl -fsSL https://raw.githubusercontent.com/seamanticist/jibe/master/install.sh | sh -s -- --build
```

Everything works — file tools, RAG, the agent loop, and shell/build tools — with one caveat: the shell sandbox needs Linux user namespaces that unrooted Android doesn't grant, so `bash`/`diagnostics` run **unsandboxed** (jibe detects this and prints `sandbox: unavailable, running unsandboxed`). Point it at a scoped workspace if that matters to you.

An on-repo [`packaging/termux/build.sh`](https://github.com/seamanticist/jibe/blob/master/packaging/termux/build.sh) recipe targets the official Termux repos for a future `pkg install jibe`.

## Raw static binaries

Fully-static, no shared-library dependencies. Drop and run:

```bash
# Linux x86_64
curl -fsSL https://github.com/seamanticist/jibe/releases/latest/download/jibe-linux-x86_64 -o jibe && chmod +x jibe
# Linux i686 (32-bit)
curl -fsSL https://github.com/seamanticist/jibe/releases/latest/download/jibe-linux-i686 -o jibe && chmod +x jibe
# macOS (Apple Silicon / Intel)
curl -fsSL https://github.com/seamanticist/jibe/releases/latest/download/jibe-macos-arm64 -o jibe && chmod +x jibe
curl -fsSL https://github.com/seamanticist/jibe/releases/latest/download/jibe-macos-x86_64 -o jibe && chmod +x jibe
```

Each release asset carries a published SHA256 (shown on the release page and verified automatically by the one-line installer).

## Latest release

**{{versionLabel}}** · [release notes & checksums ↗]({{releasesLatest}})

:::release-table

## Installer options

`--prefix ~/somewhere`, `--version {{versionLabel}}`, `--no-verify`, `--build` (force a source build). Prebuilt binaries for Linux (x86_64, i686), macOS (Apple Silicon & Intel), and Windows (x86_64). On any other platform the script builds from source automatically. Works with `curl` or `wget`.

:::tip
Building from source? See [Building from Source](/docs/building) for the CMake flags and toolchain requirements.
:::
