# utlog - ultracheap temperature logger (CH32V003)

Battery-powered ambient temperature logger on the WCH CH32V003. It samples
an NTC thermistor every 10 minutes, stores each reading as a signed byte in
the upper part of the internal flash, sleeps in standby mode (LSI-clocked) in
between, and is controlled over UART.

See [REQUIREMENTS.md](REQUIREMENTS.md) for pins, the UART protocol (T/R/S/I/M),
flash layout and all other details.

## Build & flash

```
make          # build firmware (code is confined to the lower 4 KB of flash)
make flash    # needs minichlink + attached board
```

## Start Logging
Use the host tool to reset the diary, record the starting timestamp, and set the logging interval:
```
./utlog-ctrl.py --port /dev/ttyACM0 --reset --set-time --interval 2
``
