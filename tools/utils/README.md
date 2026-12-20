# Striso development utilities

Utilities to help with Striso firmware development.

## Requirements

Works on Linux.

- liblo-dev
- libusb-1.0-0-dev

Build with `make`, this compiles the utilities and updates the USB permissions to allow
connection to the Striso binary protocol (needs sudo rights).

## Utilities

`striso_util`: low level Striso communication utility

`stribri.sh`: read data from Striso and send as OpenSoundControl on port 5510

`strivi.py`: Striso data visualisation utility

Other recommended utilities are [SendMIDI](https://github.com/gbevin/SendMIDI) and [ReceiveMIDI](https://github.com/gbevin/ReceiveMIDI).
