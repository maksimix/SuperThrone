# Throne (Formerly Nekoray)

Qt based Desktop cross-platform GUI proxy utility, empowered by [Sing-box](https://github.com/SagerNet/sing-box)

Supports Windows 11/10/8/7 / Linux / MacOS out of the box.

<img width="1123" height="799" alt="image" src="https://github.com/user-attachments/assets/a0beedf1-f003-46fa-80a3-bb63002b543f" />

### Note on MacOS releases
Apple platforms have a very strict security policy and since Throne does not have a signed certificate, you will have to remove the quarantine using `xattr -d com.apple.quarantine /path/to/throne.app`. Also to get the built-in privilege escalation to work, `Terminal` should have the `Full Disk` access.

### GitHub Releases (Portable ZIP)

[![GitHub All Releases](https://img.shields.io/github/downloads/Mahdi-zarei/nekoray/total?label=downloads-total&logo=github&style=flat-square)](https://github.com/throneproj/Throne/releases)

### RPM repository
[Throne RPM repository](https://parhelia512.github.io/) for Fedora/RHEL and openSUSE/SLE.

## Changelog

### 0.1.14 (2026-07-28)

- Connectivity probes no longer make decisions anywhere: they do not gate automatic connects, fail-over from a dead server, or the periodic speed test. On selectively jammed networks the probes read "offline" around the clock, which blocked automatic connects (while a manual start of the same server worked) and pinned Autopilot to a dead server. Whether a server works is now decided the only honest way - by trying it.
- The probes (Cloudflare, Google, ya.ru) survive as a diagnostic log line written when connects or health checks start failing: `[Net] cloudflare=down, gstatic=down, ya.ru=OK - selective jamming`. Throttled to once a minute.

### 0.1.13 (2026-07-28)

- Fixed: on selectively jammed networks (Cloudflare/Google unreachable directly, domestic services fine) Autopilot found working servers in the speed test but refused to connect - the direct connectivity probes read the machine as offline. The probe list now includes a domestic endpoint (ya.ru), so partial connectivity counts as online and the automatic connect proceeds.

### 0.1.12 (2026-07-28)

**Offline subscription transfer (group export/import)**
- *Export group to file…* (group edit dialog): writes the group's settings and every profile to a single `.throne-group.json` bundle - profiles as lossless `json://` links, plus the auto-switch selection.
- *Import group from file…* (Manage groups): applies a bundle from another machine. The target group is matched by subscription URL, then by name, and created when neither matches; re-importing updates the same group instead of piling up copies. The import reuses the regular subscription-update path, so the existing safety guards (no wipe on an empty/garbage payload, refusal of a suspicious shrink) apply.
- Measurements (latency/speeds) are deliberately not transferred - they describe the exporting machine's network. *Last update* after an import keeps the exporter's timestamp, i.e. when the data was really fetched.
- Intended workflow: update the subscription on a PC with working internet, export, carry the file over, import on the PC whose network cannot reach the subscription server.

**Network awareness**
- The OS reachability watch now runs regardless of Autopilot (it used to exist only in Autopilot mode) and also reacts to the link going *down*, not just coming back.
- When the network comes back, the current group's latency is re-measured automatically (latency only - no bandwidth test on a link that just recovered; throttled to once a minute so a flapping link cannot queue tests).
- The periodic group speed test no longer runs while the machine is offline. Previously it would overwrite the whole group with `-1`/"N/A", destroying the speed ranking until the next hourly test.
- A profile that just failed its health check now shows "not tested" instead of keeping its stale latency reading.

**Fixes**
- Fixed a build error in the concurrent speed test path (a local variable named `slots` collided with the Qt keyword macro).
- Fixed a build error in the Go core (`debug` variable shadowing the `runtime/debug` import).

### 0.1.11

- Autopilot: unattended always-connected mode - system-proxy enforcement, subscription refresh, bootstrap connect, health-check watchdog with backoff, silent self-update.

## Supported protocols

- SOCKS
- HTTP(S)
- Shadowsocks
- Trojan
- VMess
- VLESS
- TUIC
- Hysteria
- Hysteria2
- AnyTLS
- NaïveProxy
- Juicity
- TrustTunnel
- ShadowTLS
- Wireguard
- SSH
- Custom Outbound
- Custom Config
- Chaining outbounds
- Extra Core

## Subscription Formats

Various formats are supported, including share links, various JSON representation of Sing-box configs, and v2rayN link format as well as limited support for Shadowsocks and Clash formats.

## Credits

- [SagerNet/sing-box](https://github.com/SagerNet/sing-box)
- [XTLS/Xray-core](https://github.com/xtls/xray-core)
- [Qv2ray](https://github.com/Qv2ray/Qv2ray)
- [Qt](https://www.qt.io/)
- [simple-protobuf](https://github.com/tonda-kriz/simple-protobuf)
- [fkYAML](https://github.com/fktn-k/fkYAML)
- [quirc](https://github.com/dlbeer/quirc)
- [QHotkey](https://github.com/Skycoder42/QHotkey)
- [srombauts/sqlitecpp](https://github.com/srombauts/sqlitecpp)

## FAQ
**How does this project differ from the original Nekoray?** <br/>
Nekoray's developer partially abandoned the project on December of 2023, some minor updates were done recently but the project is now officially archived. This project was meant to continue the way of the original project, with lots of improvements, tons of new features and also, removal of obsolete features and simplifications.

**Why does my Anti-Virus detect Throne and/or its Core as malware?** <br/>
Throne's built-in update functionallity downloads the new release, removes the old files and replaces them with the new ones, which is quite simliar to what malwares do, remove your files and replace them with an encrypted version of your files.
Also the `System DNS` feature will change your system's DNS settings, which is also considered a dangerous action by some Anti-Virus applications.

**Is setting the `SUID` bit really needed on Linux?** <br/>
To create and manage a system TUN interface, root access is required, without it, you will have to grant the Core some `Cap_xxx_admin` and still, need to enter your password 3 to 4 times per TUN activation. You can also opt to disable the automatic privilege escalation in `Basic Settings`->`Security`, but note that features that require root access will stop working unless you manually grant the needed permissions.

**Why does my internet stop working after I force quit Throne?** <br/>
If Throne is force-quit while `System proxy` is enabled, the process ends immediately and Throne cannot reset the proxy. <br/>
Solution:
- Always close Throne normally.
- If you force quit by accident, open Throne again, enable `System proxy`, then disable it- this will reset the settings.

**Where are the downloadable route profiles/rulesets coming from?**<br/>
They are located at the [routeprofiles](https://github.com/throneproj/routeprofiles) repository.

**How does "Throne-\<version\>-debian-system-qt-x64.deb" differ from "Throne-\<version\>-debian-x64.deb" and why is the latter 3 times heavier then the former?**<br/>
The first one does not pack the Qt libraries and relies on those installed on the host. The second one packs everything needed with itself, thus being heavier. The reason the first one exists is that on legacy systems provided Qt libraries use unsupported system features. If a graphical interface fails to load for your system, you may try to download the system-qt version and install fitting Qt libraries from your package manager or compile them from source.
