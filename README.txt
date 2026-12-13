Corrected uxn-fenster source package
Build on Debian/Ubuntu:
  sudo apt install build-essential libx11-dev libasound2-dev
  cc -O2 -Wall -Wextra -Werror uxn_fenster.c -lX11 -lasound -pthread -lutil -o uxn-fenster
Build on Windows MinGW 32-bit:
  gcc -O2 -Wall -Wextra -Werror uxn_fenster.c -lgdi32 -lwinmm -o uxn-fenster.exe
Cross build on Linux:
  i686-w64-mingw32-gcc -O2 -Wall -Wextra -Werror uxn_fenster.c -lgdi32 -lwinmm -o uxn-fenster.exe

Three supplied headers/source files must be kept together.
The included PE32 executable was cross-built with GCC 14.2; native Windows runtime was not tested.
Linux smoke tests: python3 smoke-test.py (set DISPLAY for X11 test).
Audio is pumped from the main loop using the supplied push-buffer API.
Audio hardware, macOS, Windows runtime, and full Varvara device conformance remain unverified.
Windows subprocess device remains a stub as in the supplied port.

Shell terminal (Linux and macOS)
  ./uxn-fenster uxntal/drifblim.rom misc/term_skeleton.tal.txt term.rom
  ./uxn-fenster -1x term.rom

The ROM opens /bin/sh -i in the emulator window. Type commands there.
Backspace edits the input, Ctrl-C interrupts a foreground command, and
Ctrl-D or exit ends the shell. The window retains the final output.
The display uses a 40 x 20 Chicago text grid and TERM=dumb. It handles
ASCII text and basic control characters for line-oriented commands.

UxnFenster Console PTY mode
  Set mode $10 at $1e, store a NUL-terminated command address at $1c,
  then write $01 to $1f. Optionally set columns at $13 and rows at $14
  (the defaults are 80 x 24). Send input bytes to $1a. The Console
  vector receives combined output as type $20 and the exit status as
  type $80, with the byte in $12. Startup failure sets $15 and $16 to
  $ff. The command runs through /bin/sh -c with the PTY attached.
