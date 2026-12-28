# Old decoders, for tests only

These files are from [rdz_ttgo_sonde](https://github.com/dl9rdz/rdz_ttgo_sonde) (rdzTTGOsonde) by Hansi Reiser (DL9RDZ) and contributors: folder `RX_FSK/src/`, branch `dev2`, commit `cba9d3fe57730e6fedd43a5ab43e7629dd3bba18`. The decoder tests run them beside the new decoders on the same generated radio data and compare the results. They are not built into the firmware.

They are only the files the tests need, so they do not build as a program: some headers they include are not here. Please leave them as they are. A change here changes what the new decoders are compared with.

16 of the 19 files are identical to that commit. CUFSonde changed three in 2026:

| File | Change |
|---|---|
| `RS41.cpp` | Keeps calibration details, marks an old position as old when a frame has none, and checks the length of the name block |
| `Sonde.h` | Fields and functions for these details and for the scan lock |
| `Sonde.cpp` | Scan lock on descending sondes, stricter reading of numbers in settings |

Licence: GPL-2.0-or-later, except where a file says otherwise: `nav_gps_vel.cpp` and `rs92gps.cpp` are GPL-3.0, and `rsc_decode.cpp` is LGPL. See [CREDITS.md](../../../CREDITS.md) and [Licenses](../../../Licenses/).

## APRS reference

`aprs.cpp` and `aprs.h` come from `RX_FSK/src/` of rdzTTGOsonde version `dev20261226`. `aprs.cpp` keeps the original object formatter statements and their helpers. The beacon, AXUDP and KISS code and the example call signs are omitted. The test also uses the existing `Sonde.cpp` and `RS41.cpp` for the type helpers. `aprs.h` has a licence line added. These files are GPL-2.0-or-later.
