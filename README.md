<div align="center">

<img src="data/icon.svg" alt="" width="96">

# Waldrich Archive

**Opens, extracts and makes archives without ever writing over a file of yours, in dark and light glass, for KDE Plasma 6.**

![KDE Plasma 6](https://img.shields.io/badge/KDE_Plasma-6-1D99F3?logo=kde&logoColor=white)
![Qt 6](https://img.shields.io/badge/Qt-6-41CD52?logo=qt&logoColor=white)
[![GPL-3.0-or-later](https://img.shields.io/badge/license-GPL--3.0--or--later-green)](LICENSE)

<img src="docs/dark.webp" alt="The files of an archive in dark glass, three folders of it selected" width="860">
<img src="docs/light.webp" alt="The same archive in light glass, with the question where to extract it" width="860">

</div>

Made to sit next to [Vitro](https://github.com/jvwaldrich0/vitro). It works with any Plasma theme, and follows your colors and accent.

- **Look inside** without extracting: folders, find, sizes and dates. `Enter` opens one file from a private copy.
- **Extract** everything or what is selected, or drag it out into Dolphin or the desktop.
- **Make** zip, 7z, tar, tar.gz, tar.zst and tar.xz. Add to them and delete from them.
- **Passwords** with AES-256, in zip.
- **Test** an archive, and keep the whole files of a damaged one.
- **Names in old encodings** (CP437, CP850, Shift-JIS and others) are readable, and you can pick another.
- **In the menu of Dolphin**, beside the entries of Ark: open, extract here, compress.
- **Any width**: a narrow window has everything too.

| | |
|---|---|
| Opens and makes | zip, 7z, tar, tar.gz, tar.zst, tar.xz |
| Only opens | rar, iso, cab, cpio, lha, xar, ar, deb, rpm, warc, tar with bzip2, lzma, lzip, lz4 or compress, and single files with these compressions |

## Your files

- **Nothing is replaced without asking.** When a name is taken: replace, skip or keep both, for one or for all.
- **Nothing is half written.** Files are unpacked in a hidden folder beside the place they go to, and moved there whole. When you cancel, the disk fills up or the program is killed, what was there is as it was. The hidden folder of a program that was killed is removed at the next start.
- **An archive is changed by writing a new one**, reading it again, and only then changing places. If anything fails, the old one is there byte for byte.

## What an archive can't do

It may come from anywhere, so none of this is up to it:

- **Write somewhere else.** `../`, absolute paths, links and hard links that lead outside, and another program that changes the folder in the meantime don't get a file out of the place you chose. Links that lead outside are left out, and you are told.
- **Leave surprises.** Devices are left out, and files don't get the rights of their owner (setuid).
- **Fill your disk.** The free space is checked, before and during the work. More than 8 GiB from an archive a hundred times smaller asks first.
- **Take the program over.** Archives are read by a separate process that has no network, can't see your files or start programs, and is only handed the archive and the hidden folder.

The tests make archives that try each of these.

## How light

Measured against Ark 26.12, one after the other in the same virtual screen, without a graphics card, with files in memory. Seconds; the lower the better:

| | Waldrich Archive | Ark |
|---|---|---|
| Start, to the list of a small zip | 0.15 | 0.16 |
| A zip of 200,000 files | **0.65** | 1.4 |
| Memory (PSS), small zip | 76 MB | **51 MB** |
| Memory, 200,000 files | **119 MB** | 319 MB |
| Extract 400 MB, 27,000 files: zip | **1.3** | 1.9 |
| tar.zst | **0.6** | 1.2 |
| tar.xz | **2.2** | 4.3 |
| 7z | **2.2** | 2.5 |
| Compress them: zip | 7.5 | 7.8 |
| tar.gz | 7.3 | 7.8 |
| tar.zst | **0.3** | 0.7 |
| tar.xz | 11.2 | **10.5** |
| 7z | 61 | not measured |
| Processor, doing nothing | 0% | 0% |

The archives are within 3% of the size of Ark's. 1.5 million files are listed in about 2 seconds. Making a 7z is slow because it uses one core; tar.xz is about as small and uses all of them.

## Good to know

- **Passwords are only for zip.** The names of the files stay readable, as in every zip. The old and weak ZipCrypto is read, and never written. Encrypted 7z and rar can't be opened.
- **Changing an archive writes all of it again**, which takes as long as making it. The password is asked for when it has one.
- An archive with more than two million files isn't opened.
- **Permissions, dates and links** are kept, as far as the format has them. Extended attributes and access lists aren't.
- In a zip or 7z, an accent that is stored apart from its letter (as macOS does) comes out joined to it. A tar keeps the name byte for byte.
- Setuid, setgid and sticky bits are always dropped.
- **Your default app stays as it is**, see [Install](#install).
- The list of recent archives is in `~/.config/waldrich-archive`. "Forget these" in that list empties it.
- **Recent archives are found in Plasma's search**, by name, and in what else follows the [protocol of Waldrich](https://github.com/jvwaldrich0/waldrich/blob/main/docs/protocol.md). The window doesn't have to be open: a process without one answers, and ends 10 seconds after the last question. It reads only the list, never the files. "Don't remember any" in that list turns it off, and with it these results.
- From a terminal: `waldrich-archive --extract-here a.zip`, `--extract-to folder a.zip` and `--compress files…`.

### Waldrich Island

The progress shows in the notifications of Plasma, and in [Waldrich Island](https://github.com/jvwaldrich0/waldrich-island), which can stop it too. The second is in [a pull request](https://github.com/jvwaldrich0/waldrich-island/pull/54), not in a release yet.

## Not here

Compression levels, archives in several parts, making rar, encrypting 7z, comments, dragging into programs other than Dolphin and the desktop, and more than one archive in a window. Ark has most of these.

## Install

You need Qt 6.9 or later, KConfig 6, KWindowSystem 6, libarchive 3.7, Linux 5.13 or later with Landlock, CMake and a C++20 compiler. On Arch Linux:

```sh
sudo pacman -S --needed base-devel git cmake qt6-declarative qt6-svg qt6-tools kconfig kwindowsystem libarchive
git clone https://github.com/jvwaldrich0/waldrich-archive
cd waldrich-archive
./install.sh
```

It installs for your user only, in `~/.local`. **What opens your archives stays as it is.** So that this is true even where no default was ever chosen, the app doesn't announce itself for any type: use its entries in the menu of Dolphin, or open archives from its window or by dragging. To make it the default for zip:

```sh
xdg-mime default lu.waldrich.Archive.desktop application/zip
```

`./install.sh --remove` takes it out, with its menu entries, and leaves the list of recent archives.

## Keyboard

| Keys | |
|---|---|
| `Ctrl+O`, `Ctrl+N`, `Ctrl+R` | Open, new archive, recent archives |
| Arrows, `Page Up`, `Page Down`, `Home`, `End` | Move; with `Shift` select, with `Ctrl` only move |
| Letters | Go to the name that starts with them |
| `Space`, `Ctrl+A`, `Escape` | Select or not, select all, select nothing |
| `Enter` | Open the folder or the file |
| `Backspace`, `Alt+Up` | Folder above |
| `Ctrl+E` | Extract |
| `Ctrl+Shift+A`, `Delete` | Add files, delete from the archive |
| `Ctrl+T` | Test the archive |
| `Ctrl+F` | Find |
| `F5` | Load the archive again |
| `F10`, `Menu` | Menu, menu of the file |
| `Ctrl+Shift+W`, `Ctrl+W`, `Ctrl+Q` | Close the archive, close |

## Status

Early, and developed on one machine: Arch Linux, Plasma 6.7, Qt 6.12, libarchive 3.8.

- Tested on X11 and on Wayland (KWin), in virtual screens, with a real Dolphin.
- The tests make hostile and damaged archives, bombs, a full disk, a folder that changes during the work, and kill the program at random moments, in three locales. They also passed with the address and undefined behaviour checks of the compiler.
- What it makes was read back by Ark, bsdtar, unzip, tar and Python, and the other way around.
- Not tried: a real network folder or USB stick, archives of many gigabytes, a real graphics card, a screen reader.

The interface is in English, Portuguese and Spanish; the languages are in `i18n/`. To run the tests: `cmake --build build --target waldrich-archive tst_archive tst_look tst_answers && ctest --test-dir build`. `tst_answers` is there when KRunner is.

## License

[GPL-3.0-or-later](LICENSE). See [AUTHORS](AUTHORS).
