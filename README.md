# foo_openlyrics-furigana

![build-and-test workflow](https://github.com/Schrodingers-Neko/foo_openlyrics-furigana/actions/workflows/run_tests.yml/badge.svg?branch=main)

An unofficial fork of [OpenLyrics](https://github.com/jacquesh/foo_openlyrics) by Jacques Heunis, the lyrics component for [foobar2000](https://www.foobar2000.org/). It follows upstream releases and adds two features:

* **Furigana**: Japanese readings shown above lyric text, taken from embedded `[kana:...]` metadata or optionally generated offline with a downloadable dictionary.
* **Real-time sharing**: an opt-in localhost HTTP/SSE API, so other applications on your computer (browser overlays, Stream Dock plugins, second-screen displays, scripts) can show the current lyrics and album artwork in sync with playback.

This fork is not affiliated with or endorsed by the OpenLyrics project. Please report problems with this build on [this fork's issue tracker](https://github.com/Schrodingers-Neko/foo_openlyrics-furigana/issues), not upstream.

### Relationship to OpenLyrics
This build installs as `foo_openlyrics.dll` with the same component identity as the official OpenLyrics component, so it replaces OpenLyrics rather than running beside it. Your existing panels, preferences, and saved lyrics carry over. To go back, install the official OpenLyrics component again.

## About OpenLyrics

OpenLyrics is an open-source lyrics plugin for [foobar2000](https://www.foobar2000.org/) that includes its own UI panel for displaying and sources for downloading lyrics that are not available locally. It is intended to be a replacement for LyricShowPanel3 so it is fully-featured and supports lyric searching, saving and editing directly from within foobar2000.

## Features
* Buttery-smooth lyric scrolling
* Supports retrieving lyrics from local files, ID3 tags or the internet
* Customise the font & colours to perfectly suite your layout & theme
* Supports using album art or any other image as the panel background, with optional transparency and blur
* Easily edit lyrics directly inside foobar2000 with built-in support for timestamps
* Check the saved lyrics of any track in your library (regardless of whether it is currently playing)
* Apply common edits (such as removing blank lines) in just 2 clicks
* ...and more!

## Embedded furigana

Japanese readings supplied in count-based `[kana:...]` lyric metadata appear above the text in both the panel and external window. **Enable furigana** in **Preferences → OpenLyrics → Furigana** is the master switch for all readings and background generation; the lyric context menu offers the same toggle. Readings use half the lyric font size and follow the current line's highlight color.

Kana metadata may occur before or after the lyric body and is always hidden from the displayed lyrics, even when furigana is off. Indented, case-varied, and timestamp-prefixed metadata records are also hidden. Single-character and grouped readings are supported, including empty placeholders. Unsupported or misaligned metadata is hidden from the display rather than attached to the wrong text. Existing readings are preserved through supported edits and local saves; editing text with ambiguous associations clears the affected readings. Timing-bearing kana entries are not supported.

## Optional generated furigana

For Japanese lyrics without kana metadata, open **Preferences → OpenLyrics → Furigana** and choose **Download dictionary and enable**. Generation is disabled by default; the component download contains no dictionary. The optional reading dictionary is a 12.8 MiB download and uses 50.5 MiB in the foobar2000 profile. After setup, generation works offline, including in portable installations.

Generation adds dictionary readings to a temporary display copy. It does not change lyric files, tags, editor text, or uploads. Automatic detection skips Han-only lines; use **Generate furigana for these lyrics** in the lyric menu to treat the current lyrics as Japanese. Existing kana metadata takes precedence, including intentionally empty entries. Dictionary estimates may differ from the singing, especially names and poetic readings.

**Generate readings when kana metadata is absent** is the subordinate generation choice. Turning the master off cancels generation and dictionary setup, clears the memory cache, and releases the analyzer, while retaining that choice and the installed dictionary. Re-enabling works offline. Turning generation off also clears its cache and releases the analyzer. **Remove dictionary** frees its disk space. Download/repair is always an explicit action; its progress bar is visible only during download/installation. Generated annotations use a bounded in-memory cache and are regenerated after restart.

## Real-time sharing

Enable **Preferences → OpenLyrics → Sharing** to share current lyrics and album artwork with applications on the same computer. The optional localhost HTTP API includes an SSE stream for playback/lyric/artwork changes, JSON line timestamps and embedded furigana, LRC with kana metadata, and a `/v1/album-art` endpoint serving front cover images (with optional PNG scaling, `HEAD`/`ETag` caching, and preserved artwork when looping the same track). Connected displays can acquire lyrics and now-playing artwork without an OpenLyrics panel. Sharing is disabled by default and requires a token; external browser origins must be explicitly allowed.

Choose **Open demo** for a synchronized browser display. See the [API and client documentation](docs/lyrics-sharing-api.md) for setup, synchronization, and examples.

## Screenshots
> Rendered with *ReDreaming Angel* (Sān-Z & HOYO-MiX) in `Yu Gothic UI` with `#fd93c4` highlight and `[kana:...]` furigana.

Vertical scroll panel with configurable fonts, colours, and half-size furigana readings:

![Vertical scrolling OpenLyrics panel showing pink-highlighted Japanese furigana for ReDreaming Angel](.github/readme/lyrics_furigana_scroll.webp)

Built-in real-time browser sharing overlay (`/overlay`):

![Real-time localhost sharing browser overlay showing ReDreaming Angel lyrics with embedded furigana](.github/readme/sharing_overlay_furigana.png)

The editor window (with `[kana:...]` metadata preserved alongside lyrics):

![](.github/readme/editor.jpg)

## How to install
1. Find the latest [release of this fork](https://github.com/Schrodingers-Neko/foo_openlyrics-furigana/releases) that has an `fb2k-component` file attached. (The optional furigana dictionary is published there too, as a separate pre-release; you don't need to download it by hand.)
2. Download the `fb2k-component` file (don't worry about the `debug_symbols` zip file).
3. Double-click on the file you just downloaded. Assuming foobar2000 is installed, it should open up with the installation dialog. Restart foobar2000 when asked.
4. Add the "OpenLyrics Panel" to your layout.

If no component release is available yet, build from source: install Visual Studio 2022 with the "Desktop development with C++" workload and PowerShell 7 (`pwsh`), then run `msbuild /r /p:Configuration=Release /p:Platform=x64 build\foo_openlyrics.sln` from a Developer PowerShell. The build fetches its third-party libraries automatically.

## Why another lyrics plugin?
*In the original author's words:*

At the time that I started this, the most widely-used lyrics plugin was [foo_uie_lyrics3](https://www.foobar2000.org/components/view/foo_uie_lyrics3) which had several built-in sources but those had largely stopped working due to the relevant websites going down or otherwise becoming generally unavailable. The original developer seemed to be nowhere in sight though and the source for the plugin did not appear to be available anywhere online. There is an SDK for building one's own sources for foo_uie_lyrics3 but building plugins for plugins didn't really take my fancy. Other (more up-to-date) plugins did exist but were mostly distributed by people posting binaries for you to download from their Dropbox on Reddit. Running binaries published via Dropbox by random people on Reddit did not seem like the most amazing idea.

## Reporting issues
Report bugs and feature requests for this build on [this fork's issue tracker](https://github.com/Schrodingers-Neko/foo_openlyrics-furigana/issues). Furigana and sharing are specific to this fork, so please don't report them to the OpenLyrics project.

## Credits
OpenLyrics is created and maintained by Jacques Heunis. Everything in this component apart from the furigana and sharing features is their work, used under the [MIT License](LICENSE). If you'd like to support the original project, you can make a small donation using any of these links:

[![](.github/readme/bmc-button.png)](https://www.buymeacoffee.com/jacquesheunis)
[![Donate](https://liberapay.com/assets/widgets/donate.svg)](https://liberapay.com/jacquesheunis/donate)
