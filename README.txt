Corrected uxn-fenster source package
Build on Debian/Ubuntu:
  sudo apt install build-essential libx11-dev libasound2-dev
  cc -O2 -Wall -Wextra -Werror uxn_fenster.c -lX11 -lasound -pthread -o uxn-fenster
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
