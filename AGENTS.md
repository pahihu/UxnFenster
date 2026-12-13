# UxnFenster

- Keep the Varvara device ABI and the Linux, macOS, and MinGW build paths in mind when changing `uxn_fenster.c` or the Fenster headers. Build commands are in `README.txt`.
- On Linux, run `python3 smoke-test.py` from the repository root after building `uxn-fenster`. Set `DISPLAY` to exercise the X11 path as well.
- Assemble Tal programs with the bundled Drifblim ROM. For example, run `./uxn-fenster uxntal/drifblim.rom misc/uvnc.tal.txt uvnc.rom`. Keep assembled ROMs and symbol files out of source patches unless the task calls for them.
- Keep Console protocol bytes on stdout and diagnostics on stderr. Test uVNC through the documented binary `socat` transport. Check packet boundaries, the negotiated pixel format, and the rendered rectangle when changing its RFB code.
