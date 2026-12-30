# LinDirStat

Shows what takes the room on your disks, and helps you clear it. For Linux.

![The window: folder tree, file types and treemap](docs/light.png)

The folder tree is sorted by size, the list on the right shows the file types, and the treemap draws every file as an
area as large as the room it takes. The three are linked: click a block and the tree opens at that file, click a type and
its files light up.

LinDirStat is made after the way [WinDirStat](https://windirstat.net) and KDirStat work, for people who miss that on
Linux. All of its code and drawings are new. It isn't made by, or connected with, either project, nor with the other small
projects named LinDirStat.

## Install

From the [latest release](https://github.com/ssjrocks/lindirstat/releases/latest):

- **Ubuntu 24.04 and newer:** download the `.deb` and open it, or `sudo apt install ./lindirstat_*_amd64.deb`
- **Other distributions:** download the `.AppImage`, make it executable and start it

Both look for a new version once a day and can install it. That is the program's only contact with the internet, and
Settings → General turns it off.

## What it does

| | |
|---|---|
| **Scanning** | Folders, disks, network drives, phones opened in the file manager. Several threads, pause, patterns for what to leave out. As administrator if you ask for it: only a small reading helper gets the rights, never the window. |
| **Graphs** | Treemap with shaded cushions (five layouts), sunburst and flame graph. Zoom with the wheel, choose lights, colours, frames. Free space and space not accounted for can be shown too. |
| **Finding** | Largest files, duplicates, search by name, size, kind and owner, permissions that stand out, changes as they happen. |
| **Clearing** | Move to the trash, delete, delete as administrator, move elsewhere, remove empty folders, give back blocks of zeros, btrfs compression, replace duplicates by hard links or shared blocks, empty the trash, start the system's own clean-up tools. |
| **Your own commands** | Add shell commands to the Clean up menu; they get the item in `$ITEM`, `$NAME` and `$PARENT`. |
| **Reports** | Save a scan, duplicates or permissions as CSV or JSON, and open a saved scan again, on another computer if you like. |

![Dark look with the sunburst](docs/dark.png)

![Folders framed and named in the treemap](docs/frames.png)

## Good to know

- **On disk** is the room a file takes, **Size** the length of its content. They differ for sparse and compressed files.
  View → *Measure…* switches which one the graphs use.
- A file with several hard links is counted once, at the first name in path order.
- Other file systems mounted inside a scanned folder are left out unless you ask for them. `/proc`, `/sys` and the like
  are never read.
- `du` also counts the blocks of the folders themselves. LinDirStat shows files only, so its totals are slightly
  smaller; for a whole disk the difference is part of *space not accounted for*.
- Before anything is deleted, it is checked to still be what the scan saw. Folders of the system itself can't be deleted.
- Files that appeared in a folder after the scan are kept when the folder is deleted for good.

## Command line

```sh
lindirstat ~/Videos /srv                        # open the window and scan these
lindirstat --save-to scan.csv /home             # no window: write a report
lindirstat --save-dupes-to copies.json ~/Pictures
lindirstat --load-from scan.csv                 # open a saved scan
lindirstat --help
```

Exit status: 0 done, 1 failed, 2 done but something couldn't be read.

Settings are in `~/.config/lindirstat/lindirstat.ini`. To keep them beside the program, put an empty `lindirstat.ini`
next to it.

## Build

Needs CMake, a C++20 compiler, Qt 6.4 or newer and the xxHash headers.

```sh
sudo apt install cmake ninja-build g++ qt6-base-dev qt6-svg-plugins libxxhash-dev   # Ubuntu 24.04: libqt6svg6 instead of qt6-svg-plugins
cmake -S . -B build -G Ninja && cmake --build build
tools/test.sh                                                                       # tests; no window opens
```

## Licence

MIT, see [LICENSE](LICENSE). The treemap follows two published papers: *Cushion Treemaps* (van Wijk, van de Wetering, 1999)
and *Squarified Treemaps* (Bruls, Huizing, van Wijk, 2000).
