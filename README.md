# OMEGA-Floppy

A Wi-Fi floppy drive for TheA1200. The board poses as a Greaseweazle V4.1 with one Amiga
DD drive, so the emulator treats it as a real drive on DF0. You choose the disk on your phone.

- Standard Amiga disks: `.adf`, 880 KB (901,120 bytes)
- From a WebDAV server (most NAS brands have one) over HTTP or HTTPS, or uploaded from your phone or computer
- **Read-only** for now: games cannot save to the disk
- One drive, DF0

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

## A Bluetooth mouse or trackball

All USB ports in use? The board can also be the mouse, next to the drive. It is off until you switch it on.

1. **More > Bluetooth mouse**, switch it on. The drive restarts.
2. Put the mouse in pairing mode. On a Logitech: choose a free channel and hold its button until the light blinks fast.
3. Press **Pair a mouse**. From then on it comes back by itself, also after a restart.

It has to be a mouse with Bluetooth **LE**; the ESP32-S3 has no classic Bluetooth. Tested on a real TheA1200 with a
Logitech MX Ergo. Wi-Fi and Bluetooth share one antenna, so the web page can be a little slower with the mouse on.

## Known issues

- **Music can stutter while a game loads.** The drive now sends its data more slowly to give the emulator
  room; whether that is enough is still being tested. You can try other speeds while you play,
  under **More > Loading speed**.
- **A slow or half-empty web page.** Plugged straight into TheA1200, the small antenna sometimes loses a lot of
  its signal. Reload the page, and try a USB extension cable that keeps the board away from the console, TV and HDMI cable.
- **On a Windows PC** the drive sometimes stops responding about three seconds after a restart. Plug it in again.
- Programs that look for a Greaseweazle on a PC, such as DiskFlashback, may claim the drive.

## If it does not work

| What you see | Try this |
|---|---|
| The game never starts, no disk activity | Start the item again with the board plugged in. Unplug a real Greaseweazle |
| Not sure if it is the drive or the game | Press **Test disk** on the Drives tab and start an item. The screen turns green from the top; all green means that every track was read correctly, red marks an error |
| The NAS shows nothing | Check the folder and password under More > WebDAV; saving also tests the connection. The board trusts any HTTPS certificate |
| The page says that the Wi-Fi password is wrong | Type it again under More > Home Wi-Fi, or at http://192.168.4.1/wifi on the `OMEGA-Floppy` network |
| The drive is gone from its address now and then | You may have two routers with the same Wi-Fi name. The drive stays on the network it joined first; save the Wi-Fi again under More > Home Wi-Fi to let it choose anew. Better: give the two networks different names |
| The Bluetooth mouse does not come back | Move it: a sleeping mouse says nothing. Check that it is on the channel you paired; paired to something else in the meantime, pair it again |
| Forgot which network it is on | If it cannot find your Wi-Fi, the `OMEGA-Floppy` network comes back |

## Security

The web page has no password: anyone on your home network can change disks. The NAS password is stored
on the board unencrypted, so use a separate, read-only account for it. Do not open the page to the internet.

## For developers

- `src/gw_drive.h` the emulated drive, without hardware code; `src/main.cpp` USB, Wi-Fi and the web API
- `src/nas.h`, `src/propfind.h` the WebDAV client; `src/list_cache.h` the kept game list; `src/ble_mouse.cpp`, `src/hid_report.c` the Bluetooth mouse (with [NimBLE-Arduino](https://github.com/h2zero/NimBLE-Arduino)); `web/app.html` the web app in the OMEGA house style, `web/wifi.html` the setup page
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
