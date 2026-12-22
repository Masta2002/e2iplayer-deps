<h1 align="center">e2iplayer-deps</h1>
<p align="center">Native helper binaries and the C subtitle parser bundled with <a href="https://github.com/oe-mirrors/e2iplayer">E2iPlayer</a></p>

<p align="center">
  <a href="https://github.com/oe-mirrors/e2iplayer-deps"><img alt="Repository size" src="https://img.shields.io/github/repo-size/oe-mirrors/e2iplayer-deps.svg"></a>
  <a href="https://visitorbadge.io/status?path=https://github.com/oe-mirrors/e2iplayer-deps"><img alt="Views" src="https://api.visitorbadge.io/api/visitors?path=https://github.com/oe-mirrors/e2iplayer-deps&label=Views&countColor=blue&style=flat"></a>
  <a href="https://visitorbadge.io/status?path=https://github.com/oe-mirrors/e2iplayer-deps"><img alt="Visitors today" src="https://api.visitorbadge.io/api/daily?path=https://github.com/oe-mirrors/e2iplayer-deps&label=Visitors%20Today&countColor=blue&style=flat"></a>
</p>

Shipped as the `enigma2-plugin-extensions-e2iplayer-deps` package, built from the OE/OpenATV feed recipe.

---

<div align="center">
<table>
  <tr>
    <td><b>🏗️ Build</b></td>
    <td>
      <a href="https://github.com/oe-mirrors/e2iplayer-deps/actions/workflows/ci.yml"><img alt="Build deps" src="https://github.com/oe-mirrors/e2iplayer-deps/actions/workflows/ci.yml/badge.svg"></a>
      <a href="https://github.com/oe-mirrors/e2iplayer-deps/actions/workflows/sonarcloud.yml"><img alt="SonarCloud" src="https://github.com/oe-mirrors/e2iplayer-deps/actions/workflows/sonarcloud.yml/badge.svg"></a>
    </td>
  </tr>
  <tr>
    <td><b>🔍 Code quality</b></td>
    <td>
      <a href="https://sonarcloud.io/summary/new_code?id=oe-mirrors_e2iplayer-deps"><img alt="Quality Gate" src="https://sonarcloud.io/api/project_badges/measure?project=oe-mirrors_e2iplayer-deps&metric=alert_status"></a>
      <a href="https://sonarcloud.io/summary/new_code?id=oe-mirrors_e2iplayer-deps"><img alt="Reliability" src="https://sonarcloud.io/api/project_badges/measure?project=oe-mirrors_e2iplayer-deps&metric=reliability_rating"></a>
      <a href="https://sonarcloud.io/summary/new_code?id=oe-mirrors_e2iplayer-deps"><img alt="Security" src="https://sonarcloud.io/api/project_badges/measure?project=oe-mirrors_e2iplayer-deps&metric=security_rating"></a>
      <a href="https://sonarcloud.io/summary/new_code?id=oe-mirrors_e2iplayer-deps"><img alt="Maintainability" src="https://sonarcloud.io/api/project_badges/measure?project=oe-mirrors_e2iplayer-deps&metric=sqale_rating"></a>
      <br>
      <a href="https://sonarcloud.io/summary/new_code?id=oe-mirrors_e2iplayer-deps"><img alt="Bugs" src="https://sonarcloud.io/api/project_badges/measure?project=oe-mirrors_e2iplayer-deps&metric=bugs"></a>
      <a href="https://sonarcloud.io/summary/new_code?id=oe-mirrors_e2iplayer-deps"><img alt="Vulnerabilities" src="https://sonarcloud.io/api/project_badges/measure?project=oe-mirrors_e2iplayer-deps&metric=vulnerabilities"></a>
      <a href="https://sonarcloud.io/summary/new_code?id=oe-mirrors_e2iplayer-deps"><img alt="Code smells" src="https://sonarcloud.io/api/project_badges/measure?project=oe-mirrors_e2iplayer-deps&metric=code_smells"></a>
      <a href="https://sonarcloud.io/summary/new_code?id=oe-mirrors_e2iplayer-deps"><img alt="Duplicated lines" src="https://sonarcloud.io/api/project_badges/measure?project=oe-mirrors_e2iplayer-deps&metric=duplicated_lines_density"></a>
      <a href="https://sonarcloud.io/summary/overall?id=oe-mirrors_e2iplayer-deps"><img alt="Lines of code" src="https://sonarcloud.io/api/project_badges/measure?project=oe-mirrors_e2iplayer-deps&metric=ncloc"></a>
    </td>
  </tr>
  <tr>
    <td><b>🧩 Components</b><br><sub>bumped by hand</sub></td>
    <td>
      <a href="#hlsdl"><img alt="hlsdl" src="https://img.shields.io/badge/hlsdl-v0.44-blue"></a>
      <a href="#e2isubparser"><img alt="e2isubparser" src="https://img.shields.io/badge/e2isubparser-0.9.1-blue"></a>
      <a href="#lsdir"><img alt="lsdir" src="https://img.shields.io/badge/lsdir-1.0-blue"></a>
      <a href="#cmdwrap"><img alt="cmdwrap" src="https://img.shields.io/badge/cmdwrap-2.0-blue"></a>
      <br>
      <a href="#f4mdump"><img alt="f4mdump" src="https://img.shields.io/badge/f4mdump-v0.82-blue"></a>
      <a href="#e2ipow"><img alt="e2ipow" src="https://img.shields.io/badge/e2ipow-1.0-blue"></a>
      <a href="#exteplayer3png"><img alt="exteplayer3png" src="https://img.shields.io/badge/exteplayer3png-1.1-blue"></a>
    </td>
  </tr>
  <tr>
    <td><b>📈 Activity</b></td>
    <td>
      <a href="https://github.com/oe-mirrors/e2iplayer-deps/commits"><img alt="Last commit" src="https://img.shields.io/github/last-commit/oe-mirrors/e2iplayer-deps"></a>
      <a href="https://github.com/oe-mirrors/e2iplayer-deps/commits"><img alt="Commits per year" src="https://img.shields.io/github/commit-activity/y/oe-mirrors/e2iplayer-deps.svg?label=commits%2Fyear"></a>
      <a href="https://github.com/oe-mirrors/e2iplayer-deps/commits"><img alt="Commits per month" src="https://img.shields.io/github/commit-activity/m/oe-mirrors/e2iplayer-deps.svg?label=commits%2Fmonth"></a>
      <a href="https://github.com/oe-mirrors/e2iplayer-deps/commits"><img alt="Commits per week" src="https://img.shields.io/github/commit-activity/w/oe-mirrors/e2iplayer-deps.svg?label=commits%2Fweek"></a>
      <a href="https://github.com/oe-mirrors/e2iplayer-deps/graphs/contributors"><img alt="Contributors" src="https://img.shields.io/github/contributors/oe-mirrors/e2iplayer-deps?style=flat"></a>
    </td>
  </tr>
  <tr>
    <td><b>🤝 Community</b></td>
    <td>
      <a href="https://github.com/oe-mirrors/e2iplayer-deps/stargazers"><img alt="Stars" src="https://img.shields.io/github/stars/oe-mirrors/e2iplayer-deps?style=flat"></a>
      <a href="https://github.com/oe-mirrors/e2iplayer-deps/forks"><img alt="Forks" src="https://img.shields.io/github/forks/oe-mirrors/e2iplayer-deps?style=flat"></a>
      <a href="https://github.com/oe-mirrors/e2iplayer-deps/issues"><img alt="Issues" src="https://img.shields.io/github/issues/oe-mirrors/e2iplayer-deps?color=blue&style=flat"></a>
      <a href="https://github.com/oe-mirrors/e2iplayer-deps/pulls"><img alt="Pull requests welcome" src="https://img.shields.io/badge/PRs-welcome-brightgreen.svg?style=flat"></a>
    </td>
  </tr>
  <tr>
    <td><b>📃 Project</b></td>
    <td>
      <a href="#-license-information"><img alt="License GPLv3 and more" src="https://img.shields.io/badge/License-GPLv3%20%2B%20bundled-blue.svg"></a>
      <img alt="Platform Enigma2" src="https://img.shields.io/badge/Platform-Enigma2-orange.svg">
      <img alt="Top language" src="https://img.shields.io/github/languages/top/oe-mirrors/e2iplayer-deps?style=flat">
      <img alt="Architectures" src="https://img.shields.io/badge/arch-ARM%20%7C%20AArch64%20%7C%20MIPS-lightgrey.svg">
    </td>
  </tr>
</table>
<a href="https://sonarcloud.io/summary/new_code?id=oe-mirrors_e2iplayer-deps"><img alt="SonarQube Cloud" src="https://sonarcloud.io/images/project_badges/sonarcloud-light.svg"></a>
</div>

---

See [BUILDING.md](BUILDING.md) for how to build the components outside the
OE feed.

---

## lsdir

Fast directory lister used by the plugin's file browser. `lsdir --version`
prints the version string.

## cmdwrap

Command-line argument splitter.

## e2ipow

Proof of work solvers, the native versions of E2iPlayer's Python solvers
(about a hundred times faster on the box). The first argument picks the
algorithm, `e2ipow --list` prints the supported ones, `e2ipow --version`
the version string. Exit codes: 0 solved, 1 internal error, 2 usage or
unknown algorithm, 3 time limit reached.

```
e2ipow byse <pow_nonce> <difficulty> <start> <step> <timeout seconds>
-> {"solution": "<counter>" or null, "hashes": <tried>}
   Byse video player, same arguments and output as scripts/bysepow.py
```

## exteplayer3png

PNG writer plugin of exteplayer3 (`/usr/lib/exteplayer3png.so`, needs
libpng). exteplayer3 loads it with `dlopen()` when it runs with
`-G <directory>` and saves graphic subtitles (PGS / DVB / XSUB) there as PNG
files; without the plugin those subtitle tracks cannot be shown.

## e2isubparser

Python C-extension for text subtitle parsing (SRT / SSA / TTML / EBU-TT).
The TTML path uses a vendored [Expat](https://libexpat.github.io/) 2.8.5
(`e2isubparser/src/expat`, the `lib/` sources of the release tarball).

## f4mdump

Simple F4M / HDS (Adobe HTTP Dynamic Streaming) dumper. It shells out to
`wget` for the transfers rather than linking an HTTP library.

```
List bitrates:  f4mdump "/path/to/wget [extra params]" "http://url.to/Manifest.f4m"
Download:       f4mdump "/path/to/wget [extra params]" "http://url.to/Manifest.f4m" "/path/to/outfile" [bitrate]
```

## hlsdl

Downloads VOD and live HLS (`.m3u8`) streams to a single file. Handles
MPEG-2 Transport Stream and fragmented MP4 / CMAF segments, `EXT-X-MAP`
initialization segments (fMP4 and TS; a repeated map is written once, a new
one after a discontinuity also in live streams), `EXT-X-BYTERANGE`, discontinuities,
AES-128 / SAMPLE-AES decryption (each segment with the key, IV and method -
including `METHOD=NONE` - in force where it stands), and TS segments disguised
as images (an image of up to 1 MB in front of the MPEG-TS data is cut off; a PNG with
the MPEG-TS in its pixels - `KWP1` header or `kwLn` chunk - is decoded).
`EXT-X-KEY` and `EXT-X-MAP` attributes may come in any order. A segment that
cannot be fetched (an empty body counts as failed), decrypted or written fails
a VOD download (exit code 1, resumable with `-R`), as does an init segment
whose response does not match its `BYTERANGE`; with `-I` a VOD download skips
segments that cannot be fetched (decryption and write errors stay fatal). A live download skips a
segment it cannot fetch or decrypt and stops when the output cannot be written.
A live playlist answering 404 / 410 ten refreshes in a row counts as the end of
the stream: the queued segments are written and hlsdl exits 0, as after
`EXT-X-ENDLIST`.
A separate audio rendition (`EXT-X-MEDIA TYPE=AUDIO` or `-a`, TS or packed
audio with an ID3 timestamp) is muxed into TS output for VOD and live streams;
fMP4 video and fMP4 audio (both with `EXT-X-MAP`) become one fMP4 file with
both tracks. Live, every video segment gets the audio that plays during it -
paired by the media timestamps (PTS / `tfdt`), else by the `EXTINF` timelines -
so the renditions may number and cut their segments differently. fMP4 audio
with TS video cannot be muxed: hlsdl reports `fmp4-alt-audio` instead of
writing the video alone.
TLS certificates are not checked (neither the chain nor the host name), as in
E2iPlayer's own requests.

Requires `libcurl` and `libcrypto`.

```
Linux:    make && make install && make clean
Windows:  hlsdl/msvc/BUID_WINDOWS.txt
```

### Usage

`hlsdl [options] url`

```
-b ... Automatically choose the best quality.
-W ... Choose largest width lower or equal than this.
-H ... Choose largest height lower or equal than this.
-A ... Select audio language.
-v ... Verbose more information.
-q ... Print less to the console (status lines, errors and warnings; -qq: nothing).
-o ... Choose name of output file ("-" alias for stdout).
-f ... Force overwriting the output file.
-R ... Resume an interrupted VOD download (keeps a <output>.hlsdl.resume sidecar).
-F ... Force ignore detection of DRM.
-u ... Set custom HTTP User-Agent header.
-h ... Set custom HTTP header.
-p ... Set proxy uri.
-C ... Cookie file (old Netscape / Mozilla format).
-k ... Allow to replace part of AES key uri - old.
-n ... Allow to replace part of AES key uri - new.
-K ... Force AES key value (hexstring).
-d ... Print the openssl decryption command.
-t ... Print the links to the .ts files.
-s ... Set live start offset in seconds.
-i ... Set live stream download duration in seconds.
-e ... Set refresh delay in seconds.
-r ... Set max retries at open.
-w ... Set max download segment retries.
-I ... Skip VOD segments that still fail after the retries (the output has gaps; not with -R).
-a ... Set additional url to the audio media playlist (VOD and live, TS only).
-c ... Treat HTTP 206 as 200 even without a range request.
```

Not handled (E2iPlayer routes these through its own ffmpeg/gstreamer
pipeline): Widevine / PlayReady / FairPlay (CENC / cbcs), real muxing, and
bit-exact remuxing across codec parameter changes.

---

### 📜 License Information

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](https://www.gnu.org/licenses/gpl-3.0)

This repository ships more than one license. Most tools started as
samsamsam's E2iPlayer tools at [github.com/e2iplayer](https://github.com/e2iplayer)
and are maintained here since.

| Component | License | Origin |
|---|---|---|
| `lsdir`, `cmdwrap` | GPLv3 — see [LICENSE](LICENSE) | [e2iplayer/e2ibox](https://github.com/e2iplayer/e2ibox) |
| `e2isubparser` | GPLv3 — see [LICENSE](LICENSE) | [e2iplayer/e2isubparser](https://github.com/e2iplayer/e2isubparser) |
| `f4mdump` | GPLv3 — see [LICENSE](LICENSE) | [e2iplayer/f4mdump](https://github.com/e2iplayer/f4mdump) |
| `exteplayer3png` | GPLv3 — see [LICENSE](LICENSE) | [e2iplayer/exteplayer3png](https://github.com/e2iplayer/exteplayer3png) |
| `e2ipow` | GPLv3 — see [LICENSE](LICENSE) | new here, port of E2iPlayer's Python solvers |
| `hlsdl` | MIT — see [hlsdl/LICENSE](hlsdl/LICENSE) | [e2iplayer/hlsdl](https://github.com/e2iplayer/hlsdl), a fork of [selsta/hlsdl](https://github.com/selsta/hlsdl) |
| vendored Expat (in `e2isubparser`) | MIT | [libexpat](https://github.com/libexpat/libexpat) 2.8.5 |
| vendored VLC / FFmpeg subtitle snippets (in `e2isubparser`) | LGPL 2.1+ | VLC, FFmpeg |
| vendored librtmp (in `f4mdump`) | LGPL 2.1 — see [f4mdump/ext/librtmp/COPYING](f4mdump/ext/librtmp/COPYING) | rtmpdump v2.6 |
| vendored TinyXML-2 (in `f4mdump`) | zlib | [TinyXML-2](https://github.com/leethomason/tinyxml2) 11.0.0 |

The E2iPlayer components are free software; you can redistribute them
and/or modify them under the terms of the GNU General Public License as
published by the Free Software Foundation, version 3. Vendored third-party
code keeps its own upstream license.

<img width="127" height="51" alt="GPLv3 logo" src="https://www.gnu.org/graphics/gplv3-127x51.png" />

---

### 🤝 Contributing

Pull requests welcome. Fork, branch, commit with a clear message, open a
PR. CI (`build deps`) runs on every push and PR.

---

<p align="center">
  Powered 💡 by <a href="https://www.opena.tv">openATV Team</a>
</p>

README Last Modified: 2026-10-26
