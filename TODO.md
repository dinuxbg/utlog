
 - Test what we have so far.
 - Write a host tool to extract data log via serial port.
 - Does LSI RC frequency depend on temperature? Then we can post-process the raw data log and fix
   the time intervals.
 - Let the host tool write the current timestamp into AUX when erasing the log.
   Then when we read the data log, we'll also read when logging started, and thus
   calculate the time intervals.
 - Design a docking station. A simple USB-serial adapter with pins
   to connect to the logger.
 - Docking station may even be a simple passive adapter, requiring
   external USB-serial board (e.g. https://www.olimex.com/Products/USB-Modules/Interfaces/USB-SERIAL-L/).
   May support several kinds of external USB boards.
