HamClock for Windows
====================

This is HamClock @VERSION@. It is not digitally signed, so Windows may warn
you about it when you install it.

Start it from the desktop or the Start menu. The first time, enter your call
sign and location, then click Done.

Press F11 to fill the whole screen with HamClock, and F11 again to go back.
HamClock keeps its shape, so a wide screen has black bars at the sides.

To change the screen size, choose HamClock Launcher in the Start menu.

Closing the window stops HamClock. While it runs there is also a HamClock
icon in the notification area, next to the clock. Right-click it for the
Launcher, the same as in the Start menu, or Quit.

The Launcher lets you:
  - choose the screen size
  - choose which server HamClock gets its data from, including your own
  - start and stop HamClock, and see what it is doing
  - upload your ADIF log or your POTA hunted parks, and manage antennas
    (the HamClock menu)
  - choose whether it starts when you sign in to Windows
  - choose whether it keeps running after you close its window, so phones,
    tablets and other computers on your network can show it
While the Launcher is open, closing HamClock's window leaves it running:
Open HamClock shows it again.

If Windows asks whether HamClock may use the network, choose Allow if you
want other devices to show it. HamClock works on this PC either way.

To update, just run a newer installer. Your HamClock setup is kept.
To remove it, use Settings > Apps > Installed apps in Windows.

Your HamClock setup and logs are in %LOCALAPPDATA%\HamClock\data
  eeprom                     your setup
  diagnostic-log.txt         the log since HamClock started
  diagnostic-log-0.txt       the log from the time before, and so on


What is inside
--------------

HamClock.exe                 starts HamClock and shows its window
engine\usr\bin\hamclock-web-*.exe
                             HamClock itself, one for each screen size
engine\usr\bin\hamclock-web.exe
                             a copy of the one in use, so Windows Firewall
                             asks about HamClock just once
engine\usr\bin\msys-*.dll    lets a Unix program run on Windows
engine\usr\bin\sh.exe        used by HamClock to run curl for hams.at and
                             Meshtastic
licenses\                    see licenses\README.txt
