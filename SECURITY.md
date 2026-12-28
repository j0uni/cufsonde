# Security

## Know before you use it

- The receiver serves plain HTTP. Anyone on the same network can read its state and, unless a write token is set, change its settings. Do not forward its port to the Internet.
- The access point password `CUFSonde-setup` is the same on every new installation. Change it under Setup.
- The write token and the MQTT password travel unencrypted. Use them only on networks you trust.
- With the Android app output on, anyone on the same network can read the received sonde data on TCP port 14570, and send the receiver a false position.
- Without a write token, anyone on the same network can open the files of the SD card. They include the way you have travelled if the board has a GPS.
- APRS reports are public and carry your call sign. The passcode travels unencrypted.
- "Use phone GPS" opens a page on cuf.fi, because browsers give the position only to https pages. That page hands the position to the receiver's page in your browser and sends it nowhere else.
- Links leave the receiver only when you press them. "Directions" gives Google Maps the place, and "sond.cuf.fi" and "radiosondy.info" give those sites the serial number of the sonde.
- The MQTT topic `gps` tells everyone who can read the broker where you are. It is off until you set an interval.
- A prediction server learns where the sonde is that you follow. Open-Meteo gets the place rounded to 0.1 degrees. No server is asked until you choose one.
- Whoever can reach the USB port can read the saved passwords from flash or replace the firmware.
- A firmware file sent over Wi-Fi is protected by the write token only; it is not signed. The automatic update accepts only signed files.

Details are under "Security position" in [docs/API.md](docs/API.md).

## Report a vulnerability

Please use "Report a vulnerability" on the Security tab of the GitHub repository, not a public issue. Only the newest version gets fixes.
