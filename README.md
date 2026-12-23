# utlog - ultracheap temperature logger (CH32V003)

![Picture of utlog](images/utlog.jpg)

utlog is a battery-powered ambient temperature logger using the
popular 10-cent CH32V003 microcontroller.  It samples an NTC thermistor
every 10 minutes, stores each reading as a signed byte in the upper part
of the internal flash, sleeps in standby mode in between, and is controlled
over UART.  The device is extremely low cost, with BOM reaching €0.60 for
single quantities, and that is including the CR2032 battery.

See [DESIGN.md](DESIGN.md) for implementation details.

## Hardware

KiCAD design can be found in folder `hardware/temperature-logger`. With the exception of the battery holder, assembling is straightforward, albeit a bit challenging for novices due to a few 0805 SMD components.

Since a CR2032 battery holder costs several times more than the MCU itself, this hardware design invents its own one for basically zero cost. A large PCB pad is used for the battery negative contact. For the positive contact, two pin headers are soldered and bent. And finally, to keep the battery in place, an elastic band is stretched between the two hooks left on the PCB.

## Docking Station

The `hardware/dock-mini` directory contains a KiCAD design for a docking station, which allows flashing and communicating with the sensor from a host PC:

![Picture of the docking station](images/utlog-dock.jpg)

The docking station has rather simple schematics. You could even do without it, but then you'd need to hook USB UART converter and flash programmer yourself using jump wires.

## Build & flash

You'll need a RISC-V toolchain to build the firmware:

```
$ make             # build firmware
```

Then you'll need to connect [WCH-LinkE](https://www.olimex.com/Products/RISC-V/WCH/WCH-LinkE/) programmer to flash the firmware:
```
$ make cv_flash    # needs minichlink + attached board
```

## Initial Sensor Setup

Ensure that the PCB has been correctly assembled by checking the temperature reading: 
```
$ ./utlog-ctrl.py --port /dev/ttyACM0 --measure
$ ./utlog-ctrl.py --port /dev/ttyACM0 --firmware-revision
```

Set a name for the sensor:
```
$ ./utlog-ctrl.py --port /dev/ttyACM0 --name v03-sns-01
```

Optionally, calibrate the LSI-derived clock:
```
$ ./utlog-ctrl.py --port /dev/ttyACM0 --calibrate-clock
```

## Logging
Use the host tool to reset the diary, record the starting timestamp, and set the logging interval in minutes:
```
$ ./utlog-ctrl.py --port /dev/ttyACM0 --reset --set-time --interval 30
```

After a few weeks, plug the sensor into the docking station, and obtain the logs:
```
$ ./utlog-ctrl.py --port /dev/ttyACM0 --fetch temperature-table.csv
```

## Acknowledgements
 - [ch32fun](https://github.com/cnlohr/ch32fun) for the amazing SDK.
 - [Olimex](https://olimex.com) for selling affordable MCUs in EU.
 - Firmware was vibe-coded using Mistral 4.
 - PCB was designed by a biological unit using KiCad.
