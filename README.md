# OMEGA-Floppy

A Wi-Fi floppy drive for TheA1200. The board poses as a Greaseweazle V4.1 with one Amiga
DD drive, so the emulator treats it as a real drive on DF0. You choose the disk on your phone.

- Standard Amiga disks: `.adf`, 880 KB (901,120 bytes)
- From a WebDAV server (most NAS brands have one) over HTTP or HTTPS, or uploaded from your phone or computer
- Read-only until you say otherwise. **Saving is a test function**: see [Saving](#saving-test-function)
- Shows up in the Fleet of a Gotek touchscreen, which can put disks in it
- **Your NAS as a disk:** all your games in the carousel and in Workbench, see [The NAS as a disk](#the-nas-as-a-disk)
- Also a receiver for a Bluetooth mouse or trackball
- One drive, DF0. A second one, DF1, is a test function

[Install from your browser](https://retroshop.hilverda.eu/tools/omega-flasher) ·
[Downloads](https://github.com/dimitrihilverda/omega-floppy/releases) · [RetroShop](https://retroshop.hilverda.eu/projecten)

See also [OMEGA Modem](https://github.com/dimitrihilverda/omega-modem): internet for TheA1200.

## What you need

- An ESP32-S3 SuperMini and a USB-C **data** cable
- TheA1200 with a USB stick that holds Retro Games' WHDLoad package (without it the carousel says that it is missing)
- 2.4 GHz Wi-Fi

## Manual

### 1. Install the firmware

You need an ESP32-S3 SuperMini with 4 MB flash and 2 MB PSRAM. Use the
[web flasher](https://retroshop.hilverda.eu/tools/omega-flasher), or flash the merged image yourself:

```
esptool --chip esp32s3 write-flash 0x0 omega-floppy.merged.bin
```

No serial port? Hold **BOOT** while you plug the board in. This is also the way in when the board
already runs OMEGA-Floppy. Unplug it and plug it in again after flashing.

### 2. Connect it to your Wi-Fi

1. Power the board from any USB port.
2. Join the Wi-Fi network **`OMEGA-Floppy`**, password **`gotek1234`**.
3. Open **http://192.168.4.1/wifi**, pick your home network and enter its password.
4. On your home network the drive is at **http://omega-floppy.local**. If your phone cannot
   find that name, use the IP address from your router's client list.

### 3. Choose where disks come from

- **NAS:** open the page, go to **More > WebDAV**, fill in the address, folder, user name and password, and save.
  One folder per game works best; a `.jpg` or `.png` in that folder (up to 160 KB) is shown as its cover.
  Your games are then on the **WebDAV** tab: tap a letter from A to Z, search, or mark favourites with the star.
  The drive keeps the list of the main folder, so it opens at once; new games show up after some seconds, or press **Refresh**.
- **Upload:** on the **Drives** tab, pick an `.adf` on your phone or computer.

### 4. Prepare the USB stick

Unzip `omega-floppy-stick.zip` to the root of TheA1200's stick. It adds these items to
*Media Access > Programs*:

| Item | Machine |
|---|---|
| OMEGA-Floppy A500 | Kickstart 1.3, 512 KB chip + 512 KB slow memory. Best for old games |
| OMEGA-Floppy A1200 | Kickstart 3.1, 2 MB chip memory |
| OMEGA-Floppy A500 fast, A1200 fast | More memory and faster loading of ordinary tracks. Try the normal item if a game misbehaves |
| Workbench + OMEGA-Floppy | TheA1200's own Workbench with the drive on DF0 |

The last item needs `thea1200_system.vhd` and `thea1200_work.vhd` on the stick. TheA1200 makes them the first time you start Workbench.

### 5. Play

1. Plug the board into TheA1200. A short USB extension cable is a good idea, see below.
2. Load a disk on the page.
3. Start one of the items. The emulator looks for the drive only when an item **starts**, so start it
   again if you plug the board in later.
4. When a game asks for the next disk, load it on the page. The Amiga notices the swap about a second after the download.

### Updates

On the page under **More > System > Update firmware**, choose `omega-floppy-app.bin` from the latest release, or:

```
curl -F firmware=@omega-floppy-app.bin http://omega-floppy.local/api/system/ota
```

Your settings stay. The drive restarts, so do this between games.

## Saving (test function)

This has not been tried on a real TheA1200 yet, only on the bench. Do not trust it with anything you cannot miss.

Switch off **Write protect** for a disk from the NAS, and the Amiga can write to it. Your changes go into a file of their own next to it,
`<disk>.adf.save`. The original `.adf` is never written. Load the disk again and your changes are laid over it; **Load original**
gives you the untouched disk.

- The NAS account needs permission to write in that folder.
- Keep the power on until the page says that your changes are on the NAS.
- Uploaded disks cannot be saved to.

## The NAS as a disk

TheA1200 can also see a folder of your NAS as a second USB stick, with all games in it. It then shows up in the carousel under
**USB Media Access**, without the web page. Tried on a real TheA1200 with 1009 game folders.

1. Fill in your NAS under **More > WebDAV**.
2. Install Retro Games' [WHDLoad Package](https://retrogames.biz/links/thea1200/whdload) **on the NAS**, in the folder you share: the carousel wants
   it on every disk, for `.adf` games too. The folder `THEA1200` itself has to be there, next to your games, with `Kickstarts`, `whdboot` and `version.txt` in it.
   Copy the empty folders in `whdboot/save-data` as well (`Autoboots`, `Debugs`, `Savegames`), or make them by hand.
3. Switch on **More > NAS as a disk**. The drive reads all folders first; about a thousand games take a minute and a half.
4. Switch TheA1200 off and on.

New files on the NAS show up after **Refresh** and switching TheA1200 off and on.

- **More than 150 game folders?** Then the drive puts them in folders `A` to `Z`, because the file browser of TheA1200 stops somewhere after 180.
  That is only on the disk: nothing changes on your NAS.
- **Read only.** Games cannot save on it.
- **Not fast:** 75 to 170 KB/s on the bench, so 5 to 12 seconds for a whole disk.
- Room for some 9000 files. Works next to DF0, not together with DF1.
- TheA1200 numbers its sticks in the order in which it finds them. If your own items on the real stick no longer start, switch the NAS disk off and tell us.

### In Workbench

Add this line to the `.cfg` of your Workbench menu item, and the NAS is a drive on the desktop. `usb1` is the second stick that TheA1200 found:

```
filesystem2=ro,NAS:NAS:/tmp/mnt/usb1,-128
```

The folders have no icons, so choose **Show All Files** in the Window menu of Workbench.

### Games of more than one disk

In the file browser, press **A** on disk 1 and **R** on disks 2 and 3, then **Home** to start. When the game asks for the next disk, hold **Home** and press **R**.

An `.m3u` playlist does it in one press, and TheA1200 needs one for games of more than three disks. [tools/make_playlists.py](tools/make_playlists.py) makes them for a whole
collection. It only adds files:

```
python tools/make_playlists.py N:\Games            shows what it would do
python tools/make_playlists.py N:\Games --write    does it
```

## A second drive, DF1 (test function)

Switch on **DF1** on the web page and the board shows up as two drives, each with its own disk. It has only been tested on the bench, with a PC, not on a real
TheA1200, and the menu items in the stick files use DF0 only. It is off by default and does not go together with the NAS as a disk.

## With a Gotek touchscreen

Do you have the [Gotek Touchscreen interface](https://github.com/mesarim/Gotek-Touchscreen-interface)? On the same network OMEGA-Floppy appears
in its Fleet by itself, and you can send a disk to it or take one out from the screen.

## Together with other USB boards

Linux numbers serial ports in the order in which they appear, and a menu item may count on that number. So a few seconds after power-on
the drive leaves the USB bus for a moment and comes back after an [OMEGA Modem](https://github.com/dimitrihilverda/omega-modem) (v1.5-beta or newer).
The modem is then `/dev/ttyACM0` and the drive `/dev/ttyACM1`. A real Greaseweazle on the same hub came third here.

After switching TheA1200 on, wait about 20 seconds in the carousel. Switch it off and on again after you update or replug a board.

## A Bluetooth mouse or trackball

All USB ports in use? The board can also be the mouse, next to the drive. It is off until you switch it on.

1. **More > Bluetooth mouse**, switch it on. The drive restarts.
2. Put the mouse in pairing mode. On a Logitech: choose a free channel and hold its button until the light blinks fast.
3. Press **Pair a mouse**. From then on it comes back by itself, also after a restart.

It has to be a mouse with Bluetooth **LE**; the ESP32-S3 has no classic Bluetooth. Tested on a real TheA1200 with a
Logitech MX Ergo. Wi-Fi and Bluetooth share one antenna, so the web page can be a little slower with the mouse on.

## Known issues

- **A slow or half-empty web page.** Plugged straight into TheA1200, the small antenna sometimes loses a lot of
  its signal. Reload the page, and try a USB extension cable that keeps the board away from the console, TV and HDMI cable.
- **On a Windows PC** the drive sometimes stops responding about three seconds after a restart. Plug it in again.
- Programs that look for a Greaseweazle on a PC, such as DiskFlashback, may claim the drive.

## If it does not work

| What you see | Try this |
|---|---|
| Music stutters while a game loads | Try a lower speed under **More > Loading speed**. |
| The game never starts, no disk activity | Wait about 20 seconds after power-on, then start the item again with the board plugged in. Unplug a real Greaseweazle |
| Not sure if it is the drive or the game | Press **Test disk** on the Drives tab and start an item. The screen turns green from the top; all green means that every track was read correctly, red marks an error |
| The NAS shows nothing | Check the folder and password under More > WebDAV; saving also tests the connection. The board trusts any HTTPS certificate |
| The page says that the Wi-Fi password is wrong | Type it again under More > Home Wi-Fi, or at http://192.168.4.1/wifi on the `OMEGA-Floppy` network |
| The drive is gone from its address now and then | You may have two routers with the same Wi-Fi name. The drive stays on the network it joined first; save the Wi-Fi again under More > Home Wi-Fi to let it choose anew. Better: give the two networks different names |
| The Bluetooth mouse does not come back | Move it: a sleeping mouse says nothing. Check that it is on the channel you paired; paired to something else in the meantime, pair it again |
| Weak Wi-Fi far from the router | A new board starts with low power, because some cannot be joined at full power. Raise it: `curl -d q=60 http://omega-floppy.local/api/txpower` (34 is 8.5 dBm, 78 is full power) |
| Forgot which network it is on | If it cannot find your Wi-Fi, the `OMEGA-Floppy` network comes back |

## Security

The web page has no password: anyone on your home network can change disks. The NAS password is stored
on the board unencrypted, so use a separate account for it that can reach only your disks. Read-only is enough, unless you want to save. Do not open the page to the internet.

## For developers

- `src/gw_drive.h` the emulated drive, without hardware code; `src/main.cpp` USB, Wi-Fi and the web API
- `src/nas.h`, `src/propfind.h` the WebDAV client; `src/list_cache.h` the kept game list; `src/save_file.h` the file with your changes; `src/fleet.h` the touchscreen's Fleet; `src/ble_mouse.cpp`, `src/hid_report.c` the Bluetooth mouse (with [NimBLE-Arduino](https://github.com/h2zero/NimBLE-Arduino)); `web/app.html` the web app in the OMEGA house style, `web/wifi.html` the setup page
- `disk/boot.s` the self-checking test disk
- `test/propfind_test.cpp` tests the folder reader; `test/host_test.cpp` runs FloppyBridge itself against `gw_drive.h` on a PC; `test/usb_test.py` reads the test disk back from a real board
- Build: `python -m platformio run` makes `.pio/build/supermini/merged.bin`, to flash at `0x0`. `tools/package.py` makes the release files
- `GET /status` shows the state and counters; the same comes over USB when a program sets the port to 4800 baud, also without Wi-Fi; `POST /api/txpower?q=78` sets the Wi-Fi power in quarter dBm

## Credits

- [Greaseweazle](https://github.com/keirf/greaseweazle) by Keir Fraser, whose USB protocol this drive speaks,
  and [FloppyBridge](https://amiga.robsmithdev.co.uk/) by Rob Smith, which reads it in amiberry
- [szkrawcz/thea1200-real-floppy](https://github.com/szkrawcz/thea1200-real-floppy): an empty `.adf` with a `.cfg` of the
  same name becomes a menu item on TheA1200

OMEGA-Floppy is not a Greaseweazle and is not made or supported by its author. It uses the same USB identity only
because the emulator looks for that. This project is not affiliated with Retro Games Ltd.
No games, Kickstart ROMs or Amiga software are included.
The page uses the [Inter](https://rsms.me/inter/) font, under the [SIL Open Font License](web/OFL.txt).

## Licence

MIT, see [LICENSE](LICENSE).
