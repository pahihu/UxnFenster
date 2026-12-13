/*

---

### What Was Added

1. **`uxn-fenster.cfg` Configuration Loader (config_load):**
	* Automatically checks `./uxn-fenster.cfg` in the current working directory
	  (or `~/.config/uxn-fenster.cfg` / `%APPDATA%\uxn-fenster.cfg` as fallback),
	  plus an optional `-c <path>` CLI flag.
	* Supports setting `zoom = 2, right_click_mod = alt` (`alt` or `ctrl`),
	  and custom controller bindings (`bind <key> = <button>`),
	  replacing or extending the default keymap without recompiling.

2. **Right-Click & Middle-Click Emulation:**
	* `Alt + Left-Click` (configurable via `right_click_mod`) sends Varvara
	  right-click (`0x02`).
	* `Ctrl + Alt + Left-Click` sends Varvara middle-click (`0x04`).
	* Tracks which button mask (`active_mouse_mask`) was pressed on `mouse_down()`
	  so releasing either the mouse button or the modifier key cleanly releases
	  the exact same Varvara button bit in `mouse_up()` without stuck clicks.


# Window zoom factor (1 to 8)
zoom = 2

# Modifier key for right-click emulation: alt (default) or ctrl
right_click_mod = alt

# Custom Controller Bindings
# Valid buttons: a, b, select, start, up, down, left, right
# Valid keys: up, down, left, right, ctrl, alt, shift, home, space, tab, enter, esc, or a-z / 0-9
bind z = a
bind x = b
bind w = up
bind s = down
bind a = left
bind d = right

---

### Updated Build Commands (Including Audio & Threading Libraries)

Place both `fenster.h` and `fenster_audio.h` alongside `uxn_fenster.c`:

* **Linux (X11 + ALSA + pthread):**
  ```sh
  cc -O2 -DNDEBUG uxn_fenster.c -lX11 -lasound -pthread -lutil -o uxn-fenster

* **macOS (Cocoa + CoreAudio):**
	```sh
	cc -O2 -DNDEBUG uxn_fenster.c -framework Cocoa -framework AudioToolbox -o uxn-fenster

* **Windows (MinGW / GCC):**
	```sh
	gcc -O2 -DNDEBUG uxn_fenster.c -lgdi32 -lwinmm -o uxn-fenster.exe

---

### Usage Examples
* **Launch a GUI ROM at 2x or 3x scale:**
  ```sh
  ./uxn-fenster -2x piano.rom
  ./uxn-fenster -3x left.rom notes.txt

* **Run a headless CLI/assembler ROM (no window pops up):**
	```sh
	./uxn-fenster uxnasm.rom source.tal output.rom
	echo "hello" | ./uxn-fenster cli-filter.rom




*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include <math.h>

#ifndef _WIN32
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <pthread.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif
#ifdef __linux
#include <sys/prctl.h>
#endif
#else
#include <windows.h>
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#define mkdir(p, m) _mkdir(p)
#define unlink _unlink
#endif

#include "fenster.h"
#include "fenster_audio.h"

/*
Copyright (c) 2021-2026 Devine Lu Linvega, Andrew Alderwick,
Andrew Richards, Eiríkr Asheim, Sigrid Solveig Haflínudóttir
Fenster + Fenster Audio + Headless CLI + Config port for Windows / macOS / Linux.
*/

typedef signed char Sint8;
typedef unsigned char Uint8;
typedef signed short Sint16;
typedef unsigned short Uint16;
typedef void (*deo_handler)(void);
typedef Uint8 (*dei_handler)(void);

static unsigned int uxn_eval(Uint16 pc);
static Uint8 *ram, dev[0x100], stk[2][0x100], ptr[2];
static int console_vector, screen_vector, controller_vector, mouse_vector;
static int rX, rY, rA, rMX, rMY, rMA, rML, rDX, rDY, rL1, rL2;

#define BANKS 0x10
#define BANKS_CAP (BANKS * 0x10000)
#define WIDTH (64 * 8)
#define HEIGHT (40 * 8)

static inline Uint16 peek2(const Uint8 *d) { return ((Uint16)d[0] << 8) | d[1]; }
static inline void poke2(Uint8 *d, Uint16 v) { d[0] = v >> 8, d[1] = v; }

/*
@|Configuration & Custom Key Mappings ------------------------------- */

#define MAX_KEYMAP_ENTRIES 64

typedef struct {
	int fenster_key;
	Uint8 button_mask;
} KeyMapEntry;

static KeyMapEntry custom_keymap[MAX_KEYMAP_ENTRIES] = {
	{17, 0x10}, /* Up Arrow    -> Up */
	{18, 0x20}, /* Down Arrow  -> Down */
	{20, 0x40}, /* Left Arrow  -> Left */
	{19, 0x80}, /* Right Arrow -> Right */
	{26, 0x01}, /* Control     -> A */
	{28, 0x02}, /* Alt / Meta  -> B */
	{25, 0x04}, /* Shift       -> Select */
	{2,  0x08}, /* Home        -> Start */
	{0,  0x00}
};
static int custom_keymap_count = 8;
static int custom_keymap_overridden = 0;

/* Right-click modifier keycode: 28 = Alt/Meta (default), 26 = Ctrl */
static int right_click_mod_key = 28;
static int screen_zoom = 1;

static void
str_trim_lower(char *s)
{
	char *p = s;
	while(*p && isspace((unsigned char)*p)) p++;
	memmove(s, p, strlen(p) + 1);
	size_t len = strlen(s);
	while(len > 0 && isspace((unsigned char)s[len - 1]))
		s[--len] = '\0';
	for(size_t i = 0; s[i]; i++)
		s[i] = (char)tolower((unsigned char)s[i]);
}

static int
parse_key_name(const char *name)
{
	if(strcmp(name, "up") == 0) return 17;
	if(strcmp(name, "down") == 0) return 18;
	if(strcmp(name, "right") == 0) return 19;
	if(strcmp(name, "left") == 0) return 20;
	if(strcmp(name, "home") == 0) return 2;
	if(strcmp(name, "end") == 0) return 5;
	if(strcmp(name, "pgup") == 0) return 3;
	if(strcmp(name, "pgdn") == 0) return 4;
	if(strcmp(name, "shift") == 0) return 25;
	if(strcmp(name, "ctrl") == 0 || strcmp(name, "control") == 0) return 26;
	if(strcmp(name, "alt") == 0 || strcmp(name, "meta") == 0) return 28;
	if(strcmp(name, "backspace") == 0) return 8;
	if(strcmp(name, "tab") == 0) return 9;
	if(strcmp(name, "enter") == 0 || strcmp(name, "return") == 0) return 10;
	if(strcmp(name, "esc") == 0 || strcmp(name, "escape") == 0) return 27;
	if(strcmp(name, "space") == 0) return 32;
	if(strcmp(name, "del") == 0 || strcmp(name, "delete") == 0) return 127;
	if(strlen(name) == 1) {
		unsigned char c = (unsigned char)name[0];
		if(c >= 'a' && c <= 'z') return toupper(c);
		if(c >= 32 && c <= 126) return c;
	}
	return atoi(name);
}

static Uint8
parse_button_name(const char *name)
{
	if(strcmp(name, "a") == 0 || strcmp(name, "ctrl") == 0) return 0x01;
	if(strcmp(name, "b") == 0 || strcmp(name, "alt") == 0) return 0x02;
	if(strcmp(name, "select") == 0 || strcmp(name, "shift") == 0) return 0x04;
	if(strcmp(name, "start") == 0 || strcmp(name, "home") == 0) return 0x08;
	if(strcmp(name, "up") == 0) return 0x10;
	if(strcmp(name, "down") == 0) return 0x20;
	if(strcmp(name, "left") == 0) return 0x40;
	if(strcmp(name, "right") == 0) return 0x80;
	return 0x00;
}

static void
keymap_set(int fenster_key, Uint8 mask)
{
	if(fenster_key <= 0 || mask == 0) return;
	if(!custom_keymap_overridden) {
		/* Keep defaults unless explicitly replaced, or update existing key */
		custom_keymap_overridden = 1;
	}
	for(int i = 0; i < custom_keymap_count; i++) {
		if(custom_keymap[i].fenster_key == fenster_key) {
			custom_keymap[i].button_mask = mask;
			return;
		}
	}
	if(custom_keymap_count < MAX_KEYMAP_ENTRIES - 1) {
		custom_keymap[custom_keymap_count].fenster_key = fenster_key;
		custom_keymap[custom_keymap_count].button_mask = mask;
		custom_keymap_count++;
		custom_keymap[custom_keymap_count].fenster_key = 0;
	}
}

static int
config_load_file(const char *path)
{
	FILE *fp = fopen(path, "r");
	if(!fp) return 0;
	char line[256];
	while(fgets(line, sizeof(line), fp)) {
		char *comment = strchr(line, '#');
		if(comment) *comment = '\0';
		char *eq = strchr(line, '=');
		if(!eq) continue;
		*eq = '\0';
		char *lhs = line;
		char *rhs = eq + 1;
		str_trim_lower(lhs);
		str_trim_lower(rhs);
		if(!lhs[0] || !rhs[0]) continue;

		if(strcmp(lhs, "zoom") == 0) {
			int z = atoi(rhs);
			if(z >= 1 && z <= 8) screen_zoom = z;
		} else if(strcmp(lhs, "right_click_mod") == 0) {
			if(strcmp(rhs, "ctrl") == 0 || strcmp(rhs, "control") == 0)
				right_click_mod_key = 26;
			else if(strcmp(rhs, "alt") == 0 || strcmp(rhs, "meta") == 0)
				right_click_mod_key = 28;
		} else if(strncmp(lhs, "bind ", 5) == 0) {
			char *key_str = lhs + 5;
			str_trim_lower(key_str);
			int k = parse_key_name(key_str);
			Uint8 btn = parse_button_name(rhs);
			keymap_set(k, btn);
		}
	}
	fclose(fp);
	return 1;
}

static void
config_load_defaults(const char *explicit_path)
{
	if(explicit_path && config_load_file(explicit_path))
		return;
	if(config_load_file("uxn-fenster.cfg"))
		return;
#ifndef _WIN32
	const char *home = getenv("HOME");
	if(home) {
		char path[512];
		snprintf(path, sizeof(path), "%s/.config/uxn-fenster.cfg", home);
		config_load_file(path);
	}
#else
	const char *appdata = getenv("APPDATA");
	if(appdata) {
		char path[512];
		snprintf(path, sizeof(path), "%s\\uxn-fenster.cfg", appdata);
		config_load_file(path);
	}
#endif
}

/*
@|Cross-Platform Threading Primitives ------------------------------- */

#ifndef _WIN32
typedef pthread_mutex_t uxn_mutex_t;
typedef pthread_t uxn_thread_t;
static void uxn_mutex_init(uxn_mutex_t *m) { pthread_mutex_init(m, NULL); }
static void uxn_mutex_lock(uxn_mutex_t *m) { pthread_mutex_lock(m); }
static void uxn_mutex_unlock(uxn_mutex_t *m) { pthread_mutex_unlock(m); }
static void uxn_mutex_destroy(uxn_mutex_t *m) { pthread_mutex_destroy(m); }
#else
typedef CRITICAL_SECTION uxn_mutex_t;
typedef HANDLE uxn_thread_t;
static void uxn_mutex_init(uxn_mutex_t *m) { InitializeCriticalSection(m); }
static void uxn_mutex_lock(uxn_mutex_t *m) { EnterCriticalSection(m); }
static void uxn_mutex_unlock(uxn_mutex_t *m) { LeaveCriticalSection(m); }
static void uxn_mutex_destroy(uxn_mutex_t *m) { DeleteCriticalSection(m); }
#endif

/*
@|System ------------------------------------------------------------ */

static char *system_boot_path;
static void emu_screenshot(void);
static void audio_reset(void);

static void
system_print(char *name, int r)
{
	Uint8 i;
	fprintf(stderr, "%s%c", name, ptr[r] - 8 ? ' ' : '|');
	for(i = ptr[r] - 8; i != ptr[r]; i++)
		fprintf(stderr, "%02x%c", stk[r][i], i == 0xff ? '|' : ' ');
	fprintf(stderr, "<%02x\n", ptr[r]);
}

static unsigned int
system_load(const char *rom_path)
{
	FILE *f = fopen(rom_path, "rb");
	if(!f) return 0;
	unsigned int i = 0, l = fread(ram + 0x100, 0xff00, 1, f);
	while(l && ++i < BANKS)
		l = fread(ram + i * 0x10000, 0x10000, 1, f);
	fclose(f);
	return 1;
}

static unsigned int
system_boot(char *rom_path, const unsigned int has_args)
{
	ram = (Uint8 *)calloc(BANKS_CAP, sizeof(Uint8));
	system_boot_path = rom_path;
	dev[0x17] = has_args;
	return ram && system_load(rom_path);
}

static unsigned int
system_reboot(const unsigned int soft)
{
	audio_reset();
	memset(dev, 0, 0x100);
	memset(stk[0], 0, 0x100);
	memset(stk[1], 0, 0x100);
	if(soft)
		memset(ram + 0x100, 0, 0xff00);
	else
		memset(ram, 0, 0x10000);
	ptr[0] = ptr[1] = 0;
	console_vector = screen_vector = controller_vector = mouse_vector = 0;
	rX = rY = rA = rMX = rMY = rMA = rML = rDX = rDY = rL1 = rL2 = 0;
	return system_load(system_boot_path);
}

static void
system_deo_expansion(void)
{
	const Uint16 exp = peek2(dev + 2);
	Uint8 *aptr = ram + exp;
	unsigned int cmd = ram[exp];
	unsigned int length = peek2(aptr + 1);
	unsigned int bank = (unsigned int)peek2(aptr + 3) * 0x10000u;
	unsigned int addr = peek2(aptr + 5);
	if(length > 0x10000 - addr)
		length = 0x10000 - addr;
	if(cmd == 0x0) {
		if(bank < BANKS_CAP)
			memset(ram + bank + addr, ram[exp + 7], length);
	} else if(cmd == 1 || cmd == 2) {
		unsigned int dst_bank = (unsigned int)peek2(aptr + 7) * 0x10000u;
		unsigned int dst_addr = peek2(aptr + 9);
		if(length > 0x10000 - dst_addr)
			length = 0x10000 - dst_addr;
		if(bank < BANKS_CAP && dst_bank < BANKS_CAP)
			memmove(ram + dst_bank + dst_addr, ram + bank + addr, length);
	} else
		fprintf(stderr, "Unknown command: %02x\n", ram[exp]);
}

static void
system_deo_print(void)
{
	if(dev[0xe] & 0x1)
		system_print("WST", 0), system_print("RST", 1);
	if(dev[0xe] & 0x2)
		emu_screenshot();
}

static Uint8 system_dei_wst(void) { return ptr[0]; }
static Uint8 system_dei_rst(void) { return ptr[1]; }
static void system_deo_wst(void) { ptr[0] = dev[4]; }
static void system_deo_rst(void) { ptr[1] = dev[5]; }

/*
@|Console & Non-Blocking Stdin Thread ------------------------------- */

#define CONSOLE_STD 0x1
#define CONSOLE_ARG 0x2
#define CONSOLE_EOA 0x3
#define CONSOLE_END 0x4

#define CMD_LIVE 0x15
#define CMD_EXIT 0x16
#define CMD_ADDR 0x1c
#define CMD_MODE 0x1e
#define CMD_PTY 0x10
#define CONSOLE_PTY_DATA 0x20
#define CONSOLE_PTY_EXIT 0x80

#define STDIN_RING_SIZE 4096
static uxn_mutex_t stdin_mutex;
static uxn_thread_t stdin_thread;
static int stdin_ring[STDIN_RING_SIZE];
static unsigned int stdin_head = 0, stdin_tail = 0;
static int stdin_running = 0;
static int stdin_eof = 0;
static int
stdin_push(int c)
{
	for(;;) {
		uxn_mutex_lock(&stdin_mutex);
		if(!stdin_running) {
			uxn_mutex_unlock(&stdin_mutex);
			return 0;
		}
		unsigned int next = (stdin_head + 1) % STDIN_RING_SIZE;
		if(next != stdin_tail) {
			stdin_ring[stdin_head] = c;
			stdin_head = next;
			uxn_mutex_unlock(&stdin_mutex);
			return 1;
		}
		uxn_mutex_unlock(&stdin_mutex);
		/* Stop reading until the emulated Console consumes a byte. */
		fenster_sleep(1);
	}
}
static int
stdin_pop(int *out)
{
int has = 0;
uxn_mutex_lock(&stdin_mutex);
if(stdin_head != stdin_tail) {
*out = stdin_ring[stdin_tail];
stdin_tail = (stdin_tail + 1) % STDIN_RING_SIZE;
has = 1;
}
uxn_mutex_unlock(&stdin_mutex);
return has;
}
#ifndef _WIN32
static void *
stdin_thread_proc(void *arg)
{
(void)arg;
for(;;) {
	int c = fgetc(stdin);
	if(!stdin_push(c) || c == EOF)
		break;
}
return NULL;
}
#else
static DWORD WINAPI
stdin_thread_proc(LPVOID arg)
{
(void)arg;
for(;;) {
	int c = fgetc(stdin);
	if(!stdin_push(c) || c == EOF)
		break;
}
return 0;
}
#endif
static void
stdin_start(void)
{
uxn_mutex_init(&stdin_mutex);
if(dev[CMD_MODE] & CMD_PTY) {
stdin_eof = 1;
return;
}
stdin_running = 1;
#ifndef _WIN32
pthread_create(&stdin_thread, NULL, stdin_thread_proc, NULL);
pthread_detach(stdin_thread);
#else
stdin_thread = CreateThread(NULL, 0, stdin_thread_proc, NULL, 0, NULL);
if(stdin_thread) CloseHandle(stdin_thread);
#endif
}
static void
stdin_stop(void)
{
uxn_mutex_lock(&stdin_mutex);
stdin_running = 0;
uxn_mutex_unlock(&stdin_mutex);
/* Reader may still be blocked in fgetc until process exit. */
}
static void
console_input(int c, unsigned int type)
{
if(c == EOF) c = 0, type = CONSOLE_END;
dev[0x12] = c, dev[0x17] = type;
if(console_vector)
uxn_eval(console_vector);
}
static void
console_drain_stdin(void)
{
int c;
while(!dev[0x0f] && stdin_pop(&c)) {
if(c == EOF) {
	stdin_eof = 1;
	console_input('\n', CONSOLE_END);
} else {
	console_input(c, CONSOLE_STD);
}
}
}
#ifndef _WIN32
static char *fork_args[4] = {"/bin/sh", "-c", "", NULL};
static int child_mode;
static int to_child_fd[2];
static int from_child_fd[2];
static int saved_in;
static int saved_out;
static pid_t child_pid;
static Uint8
child_exit_status(int status)
{
if(WIFEXITED(status)) return WEXITSTATUS(status);
if(WIFSIGNALED(status)) return 128 + WTERMSIG(status);
return 0xff;
}
/* PTY mode keeps host stdin/stdout intact. The UI thread owns the master. */
static pid_t terminal_pid;
static int terminal_fd = -1;
static unsigned int terminal_generation;
static Uint8 terminal_input[4096];
static size_t terminal_input_len;

static int
terminal_active(void)
{
	return terminal_fd >= 0;
}

static void
terminal_close(void)
{
	terminal_generation++;
	if(terminal_fd >= 0) {
		close(terminal_fd);
		terminal_fd = -1;
	}
	if(terminal_pid) {
		/* Cover the shell's process group and a child still setting up its session. */
		kill(-terminal_pid, SIGHUP);
		kill(terminal_pid, SIGKILL);
		while(waitpid(terminal_pid, NULL, 0) < 0 && errno == EINTR) {}
		terminal_pid = 0;
	}
	terminal_input_len = 0;
}

static void
terminal_start(void)
{
	const unsigned int addr = peek2(&dev[CMD_ADDR]);
	const char *command = (const char *)&ram[addr];
	struct winsize size = {0};
	int master = -1;
	pid_t pid;

	dev[CMD_LIVE] = dev[CMD_EXIT] = 0xff;
	if(!memchr(command, 0, 0x10000 - addr))
		return;
	size.ws_col = dev[0x13] ? dev[0x13] : 80;
	size.ws_row = dev[0x14] ? dev[0x14] : 24;
	pid = forkpty(&master, NULL, NULL, &size);
	if(pid < 0)
		return;
	if(pid == 0) {
		execl("/bin/sh", "sh", "-c", command, (char *)NULL);
		_exit(127);
	}
	terminal_pid = pid;
	terminal_fd = master;
	if(fcntl(master, F_SETFD, FD_CLOEXEC) < 0 ||
	   fcntl(master, F_SETFL, O_NONBLOCK) < 0) {
		terminal_close();
		return;
	}
	dev[CMD_LIVE] = 1;
	dev[CMD_EXIT] = 0;
}

static void
terminal_poll(void)
{
	Uint8 data[4096];
	ssize_t count;
	int status;
	unsigned int generation = terminal_generation;

	if(terminal_fd >= 0) {
		if(terminal_input_len) {
			count = write(terminal_fd, terminal_input, terminal_input_len);
			if(count > 0) {
				terminal_input_len -= count;
				memmove(terminal_input, terminal_input + count, terminal_input_len);
			}
		}
		count = read(terminal_fd, data, sizeof(data));
		if(count > 0) {
			for(ssize_t i = 0; i < count && !dev[0x0f]; i++) {
				console_input(data[i], CONSOLE_PTY_DATA);
				if(generation != terminal_generation)
					return;
			}
			return;
		}
		if(count == 0 || (errno != EAGAIN && errno != EINTR)) {
			/* Linux reports EIO when the last slave descriptor closes. */
			close(terminal_fd);
			terminal_fd = -1;
			terminal_input_len = 0;
		}
	}
	/* Deliver all queued output before the exit event. */
	if(terminal_fd < 0 && terminal_pid &&
	   waitpid(terminal_pid, &status, WNOHANG) == terminal_pid) {
		terminal_pid = 0;
		dev[CMD_LIVE] = 0xff;
		dev[CMD_EXIT] = child_exit_status(status);
		console_input(dev[CMD_EXIT], CONSOLE_PTY_EXIT);
	}
}

static void
console_deo_proc(void)
{
	if(terminal_active() && terminal_input_len < sizeof(terminal_input))
		terminal_input[terminal_input_len++] = dev[0x1a];
	else if(!terminal_active())
		fprintf(stderr, "%02x", dev[0x1a]);
}

static int terminal_pending(void) { return terminal_active() || terminal_pid != 0; }

static void
clean_after_child(void)
{
child_pid = 0;
if(child_mode & 0x01) {
close(to_child_fd[1]);
dup2(saved_out, 1);
}
if(child_mode & (0x04 | 0x02)) {
close(from_child_fd[0]);
dup2(saved_in, 0);
}
child_mode = 0;
saved_in = -1;
saved_out = -1;
}
static void
start_fork_pipe(void)
{
pid_t pid;
pid_t parent_pid = getpid();
int addr = peek2(&dev[CMD_ADDR]);
fflush(stdout);
if(child_mode & 0x08) {
dev[CMD_EXIT] = dev[CMD_LIVE] = 0x00;
return;
}
if(child_mode & 0x01) {
if(pipe(to_child_fd) == -1) {
dev[CMD_EXIT] = dev[CMD_LIVE] = 0xff;
return;
}
}
if(child_mode & (0x04 | 0x02)) {
if(pipe(from_child_fd) == -1) {
dev[CMD_EXIT] = dev[CMD_LIVE] = 0xff;
return;
}
}
fork_args[2] = (char *)&ram[addr];
pid = fork();
if(pid < 0) {
dev[CMD_EXIT] = dev[CMD_LIVE] = 0xff;
} else if(pid == 0) {
#ifdef linux
if(prctl(PR_SET_PDEATHSIG, SIGTERM) == -1) exit(6);
if(getppid() != parent_pid) exit(13);
#endif
if(child_mode & 0x01) {
dup2(to_child_fd[0], 0);
close(to_child_fd[1]);
}
if(child_mode & (0x04 | 0x02)) {
if(child_mode & 0x02) dup2(from_child_fd[1], 1);
if(child_mode & 0x04) dup2(from_child_fd[1], 2);
close(from_child_fd[0]);
}
fflush(stdout);
execvp(fork_args[0], fork_args);
exit(1);
} else {
child_pid = pid;
dev[CMD_LIVE] = 0x01;
dev[CMD_EXIT] = 0x00;
if(child_mode & 0x01) {
saved_out = dup(1);
dup2(to_child_fd[1], 1);
close(to_child_fd[0]);
}
if(child_mode & (0x04 | 0x02)) {
saved_in = dup(0);
dup2(from_child_fd[0], 0);
close(from_child_fd[1]);
}
}
}
static void
check_child(void)
{
int wstatus;
if(child_pid) {
if(waitpid(child_pid, &wstatus, WNOHANG) == child_pid) {
dev[CMD_LIVE] = 0xff;
dev[CMD_EXIT] = child_exit_status(wstatus);
clean_after_child();
} else {
dev[CMD_LIVE] = 0x01;
dev[CMD_EXIT] = 0x00;
}
}
}
static void
kill_child(void)
{
int wstatus;
if(child_pid) {
kill(child_pid, 9);
while(waitpid(child_pid, &wstatus, 0) < 0 && errno == EINTR) {}
if(WIFEXITED(wstatus) || WIFSIGNALED(wstatus)) {
dev[CMD_LIVE] = 0xff;
dev[CMD_EXIT] = child_exit_status(wstatus);
clean_after_child();
}
}
}
static void console_close(void) { terminal_close(); kill_child(); }

static void
console_deo_fork(void)
{
	fflush(stderr);
	console_close();
	if(dev[CMD_MODE] & CMD_PTY) {
		terminal_start();
	} else {
		child_mode = dev[CMD_MODE];
		start_fork_pipe();
	}
}
#else
static void check_child(void) { dev[CMD_LIVE] = 0xff; dev[CMD_EXIT] = 0xff; }
static void console_deo_fork(void) { dev[CMD_LIVE] = 0xff; dev[CMD_EXIT] = 0xff; }
static void console_close(void) {}
static int terminal_pending(void) { return 0; }
static void terminal_poll(void) {}
static void console_deo_proc(void) { fprintf(stderr, "%02x", dev[0x1a]); }
#endif
static Uint8 console_dei_childlive(void) { check_child(); return dev[CMD_LIVE]; }
static Uint8 console_dei_childexit(void) { check_child(); return dev[CMD_EXIT]; }
static void console_deo_vector(void) { console_vector = peek2(&dev[0x10]); }
static void console_deo_stdout(void) { fputc(dev[0x18], stdout), fflush(stdout); }
static void console_deo_stderr(void) { fputc(dev[0x19], stderr), fflush(stderr); }
static void console_deo_debug2(void) { fprintf(stderr, "%02x%02x", dev[0x1a], dev[0x1b]); }
/*
@|Audio (Varvara 4-Channel Synthesizer -> fenster_audio.h) ---------- */
#define SAMPLE_FREQUENCY 44100.0f
#define POLYPHONY 4
typedef struct {
Uint8 *data;
unsigned int len;
unsigned int count;
unsigned int advance;
unsigned int period;
unsigned int age;
unsigned int a, d, s, r;
unsigned int i;
Uint8 volume[2];
Uint8 pitch;
Uint8 repeat;
Uint16 vector;
} UxnAudio;
static UxnAudio audio_chan[POLYPHONY];
static uxn_mutex_t audio_mutex;
static volatile Uint8 audio_pending_vectors = 0;
static struct fenster_audio fa;
static int audio_opened = 0;
static int audio_used = 0;
static const unsigned int audio_notes[128] = {
0x000ae5, 0x000b8b, 0x000c3b, 0x000cf5, 0x000dba, 0x000e8b, 0x000f69, 0x001053,
0x00114c, 0x001253, 0x00136a, 0x001492, 0x0015cb, 0x001717, 0x001876, 0x0019eb,
0x001b75, 0x001d17, 0x001ed2, 0x0020a7, 0x002298, 0x0024a7, 0x0026d5, 0x002924,
0x002b96, 0x002e2e, 0x0030ed, 0x0033d6, 0x0036eb, 0x003a2f, 0x003da4, 0x00414e,
0x004531, 0x00494e, 0x004daa, 0x005248, 0x00572c, 0x005c5c, 0x0061da, 0x0067ac,
0x006dd6, 0x00745e, 0x007b49, 0x00829c, 0x008a62, 0x00929c, 0x009b54, 0x00a490,
0x00ae59, 0x00b8b8, 0x00c3b4, 0x00cf58, 0x00dbac, 0x00e8bc, 0x00f692, 0x010539,
0x0114c4, 0x012539, 0x0136a8, 0x014920, 0x015cb2, 0x017170, 0x018768, 0x019eb0,
0x01b758, 0x01d178, 0x01ed24, 0x020a72, 0x022988, 0x024a72, 0x026d50, 0x029240,
0x02b964, 0x02e2e0, 0x030ed0, 0x033d60, 0x036eb0, 0x03a2f0, 0x03da48, 0x0414e4,
0x045310, 0x0494e4, 0x04daa0, 0x052480, 0x0572c8, 0x05c5c0, 0x061da0, 0x067ac0,
0x06dd60, 0x0745e0, 0x07b490, 0x0829c8, 0x08a620, 0x0929c8, 0x09b540, 0x0a4900,
0x0ae590, 0x0b8b80, 0x0c3b40, 0x0cf580, 0x0dbac0, 0x0e8bc0, 0x0f6920, 0x105390,
0x114c40, 0x125390, 0x136a80, 0x149200, 0x15cb20, 0x171700, 0x187680, 0x19eb00,
0x1b7580, 0x1d1780, 0x1ed240, 0x20a720, 0x229880, 0x24a720, 0x26d500, 0x292400,
0x2b9640, 0x2e2e00, 0x30ed00, 0x33d600, 0x36eb00, 0x3a2f00, 0x3da480, 0x414e40};
static int
audio_envelope(UxnAudio *c, unsigned int age)
{
if(!c->r) return 0x0888;
if(age < c->a) return 0x0888 * age / c->a;
if(age < c->d) return 0x0444 * (2 * c->d - c->a - age) / (c->d - c->a);
if(age < c->s) return 0x0444;
if(age < c->r) return 0x0444 * (c->r - age) / (c->r - c->s);
c->advance = 0;
return 0x0000;
}
static void
audio_render_channel(UxnAudio *c, int ch_idx, float *out, size_t nframes)
{
(void)ch_idx;
if(!c->advance || !c->period) {

return;
}
while(nframes--) {
c->count += c->advance;
c->i += c->count / c->period;
c->count %= c->period;
if(c->i >= c->len) {
if(!c->repeat) {
c->advance = 0;

if(c->vector)
audio_pending_vectors |= (1 << ch_idx);
return;
}
c->i %= c->len;
}
int s = (Sint8)(c->data[c->i] + 0x80) * audio_envelope(c, c->age++);
if(!c->advance && c->vector)
audio_pending_vectors |= (1 << ch_idx);
int sl = s * c->volume[0] / 0x180;
int sr = s * c->volume[1] / 0x180;

*out++ += (float)(sl + sr) / 65536.0f;
}
}
static void
audio_callback(float *buf, size_t nframes)
{
memset(buf, 0, nframes * sizeof(float));
uxn_mutex_lock(&audio_mutex);
for(int i = 0; i < POLYPHONY; i++)
audio_render_channel(&audio_chan[i], i, buf, nframes);
uxn_mutex_unlock(&audio_mutex);
}
static void
audio_start_channel(int ch_idx)
{
audio_used = 1;
Uint8 *d = &dev[0x30 + (ch_idx << 4)];
UxnAudio *c = &audio_chan[ch_idx];
Uint16 addr = peek2(d + 0xa);
Uint16 len = peek2(d + 0xc);
Uint8 pitch = d[0xf] & 0x7f;
uxn_mutex_lock(&audio_mutex);
c->vector = peek2(d + 0x0);
c->len = len;
c->data = &ram[addr];
c->volume[0] = d[0xe] >> 4;
c->volume[1] = d[0xe] & 0xf;
c->repeat = !(d[0xf] & 0x80);
c->i = 0;
c->count = 0;
c->age = 0;
if(pitch < 108 && len) {
c->advance = audio_notes[pitch];
c->period = (len <= 256) ? (256 * 0x2000 / len) : 0x2000;
} else {
c->advance = 0;
c->period = 0;
}
unsigned int a = (d[0x8] >> 4) * 2756;
unsigned int dec = (d[0x8] & 0xf) * 2756;
unsigned int s = (d[0x9] >> 4) * 2756;
unsigned int r = (d[0x9] & 0xf) * 2756;
c->a = a;
c->d = a + dec;
c->s = a + dec + s;
c->r = a + dec + s + r;
uxn_mutex_unlock(&audio_mutex);
}
static Uint8
audio_get_position(int ch_idx)
{
Uint16 pos;
uxn_mutex_lock(&audio_mutex);
pos = (Uint16)audio_chan[ch_idx].i;
uxn_mutex_unlock(&audio_mutex);
dev[0x33 + (ch_idx << 4)] = pos & 0xff;
return pos >> 8;
}
static Uint8
audio_get_vu(int ch_idx)
{
UxnAudio *c = &audio_chan[ch_idx];
if(!c->advance || !c->r) return 0;
int env = audio_envelope(c, c->age);
return (Uint8)((env >> 8) & 0xf);
}
static void
audio_reset(void)
{
uxn_mutex_lock(&audio_mutex);
memset(audio_chan, 0, sizeof(audio_chan));
audio_pending_vectors = 0;
uxn_mutex_unlock(&audio_mutex);
}
static void
audio_update_vectors(void)
{
Uint8 pending = audio_pending_vectors;
if(!pending) return;
audio_pending_vectors = 0;
for(int i = 0; i < POLYPHONY; i++) {
if(pending & (1 << i)) {
Uint16 vec = peek2(&dev[0x30 + (i << 4)]);
if(vec) uxn_eval(vec);
}
}
}
static int
audio_init(void)
{
uxn_mutex_init(&audio_mutex);
return 1;
}
static void
audio_pump(void)
{
static float buffer[FENSTER_AUDIO_BUFSZ];
static int attempted;
if(!audio_used) return;
if(!attempted) {
attempted = 1;
if(fenster_audio_open(&fa) == 0) {
audio_opened = 1;
}
}
if(audio_opened) {
int n = fenster_audio_available(&fa);
if(n > FENSTER_AUDIO_BUFSZ) n = FENSTER_AUDIO_BUFSZ;
if(n > 0) {
audio_callback(buffer, n);
fenster_audio_write(&fa, buffer, n);
}
}
}
static void
audio_close(void)
{
if(audio_opened) {
fenster_audio_close(&fa);
audio_opened = 0;
}
uxn_mutex_destroy(&audio_mutex);
}
static Uint8 audio0_dei_pos(void) { return audio_get_position(0); }
static Uint8 audio1_dei_pos(void) { return audio_get_position(1); }
static Uint8 audio2_dei_pos(void) { return audio_get_position(2); }
static Uint8 audio3_dei_pos(void) { return audio_get_position(3); }
static Uint8 audio0_dei_vu(void)  { return audio_get_vu(0); }
static Uint8 audio1_dei_vu(void)  { return audio_get_vu(1); }
static Uint8 audio2_dei_vu(void)  { return audio_get_vu(2); }
static Uint8 audio3_dei_vu(void)  { return audio_get_vu(3); }
static void audio0_deo_pitch(void) { audio_start_channel(0); }
static void audio1_deo_pitch(void) { audio_start_channel(1); }
static void audio2_deo_pitch(void) { audio_start_channel(2); }
static void audio3_deo_pitch(void) { audio_start_channel(3); }
/*
@|Screen ------------------------------------------------------------ */
static int screen_reqsize, screen_reqdraw;
static int screen_width, screen_height, screen_wmar2, screen_hmar2;
static int screen_used = 0;
static uint32_t *screen_pixels, screen_palette[16];
static Uint8 *screen_layers;
static const Uint8 blend_lut[16][2][4] = {
{{0, 0, 1, 2}, {0, 0, 4, 8}},
{{0, 1, 2, 3}, {0, 4, 8, 12}},
{{0, 2, 3, 1}, {0, 8, 12, 4}},
{{0, 3, 1, 2}, {0, 12, 4, 8}},
{{1, 0, 1, 2}, {4, 0, 4, 8}},
{{1, 1, 2, 3}, {4, 4, 8, 12}},
{{1, 2, 3, 1}, {4, 8, 12, 4}},
{{1, 3, 1, 2}, {4, 12, 4, 8}},
{{2, 0, 1, 2}, {8, 0, 4, 8}},
{{2, 1, 2, 3}, {8, 4, 8, 12}},
{{2, 2, 3, 1}, {8, 8, 12, 4}},
{{2, 3, 1, 2}, {8, 12, 4, 8}},
{{3, 0, 1, 2}, {12, 0, 4, 8}},
{{3, 1, 2, 3}, {12, 4, 8, 12}},
{{3, 2, 3, 1}, {12, 8, 12, 4}},
{{3, 3, 1, 2}, {12, 12, 4, 8}}};
static void emu_redraw(void), emu_resize(void);
static void
system_deo_colorize(void)
{
unsigned int i, shift;
uint32_t colors[4];
for(i = 0, shift = 4; i < 4; ++i, shift ^= 4) {
Uint8
r = dev[0x8 + i / 2] >> shift & 0xf,
g = dev[0xa + i / 2] >> shift & 0xf,
b = dev[0xc + i / 2] >> shift & 0xf;
colors[i] = 0xff000000 | (r << 16) | (g << 8) | b;
colors[i] |= (colors[i] & 0x00ffffff) << 4;
}
for(i = 0; i < 16; i++)
screen_palette[i] = colors[i < 4 ? i : i >> 2];
screen_reqdraw = 1;
}
static void *
screen_request(void *buf, int *size, int length)
{
if(length > *size) {
void *b2 = realloc(buf, length);
if(!b2) {
fprintf(stderr, "Screen out of memory.\n");
exit(1);
}
*size = length, buf = b2;
}
return buf;
}
static void
screen_resize(int width, int height)
{
if(width != screen_width || height != screen_height) {
static int size;
int length;
screen_width = width, screen_wmar2 = width + 0x10;
poke2(&dev[0x22], screen_width);
screen_height = height, screen_hmar2 = height + 0x10;
poke2(&dev[0x24], screen_height);
length = screen_wmar2 * screen_hmar2;
screen_layers = screen_request(screen_layers, &size, length);
memset(screen_layers, 0, length);
screen_reqsize = screen_reqdraw = 1;
}
}
static void
screen_redraw(void)
{
if(!screen_pixels) return;
int y;
uint32_t *dst_ptr = screen_pixels;
if(screen_zoom == 1) {
Uint8 *src_ptr = &screen_layers[8 * screen_wmar2 + 8];
for(y = 0; y < screen_height; y++) {
uint32_t *dst_end = dst_ptr + screen_width;
while(dst_ptr < dst_end)
*dst_ptr++ = screen_palette[*src_ptr++];
src_ptr += 0x10;
}
} else {
const int stride = screen_width * screen_zoom;
const int zoom_stride = screen_zoom * stride;
const size_t row_bytes = stride * sizeof(*screen_pixels);
Uint8 *src_row = screen_layers + 8 * screen_wmar2 + 8;
for(y = 0; y < screen_height; y++, src_row += screen_wmar2, dst_ptr += zoom_stride) {
int x, k, l;
uint32_t *dst = dst_ptr;
Uint8 *src = src_row;
for(x = 0; x < screen_width; x++, src++) {
const uint32_t c = screen_palette[*src];
for(l = 0; l < screen_zoom; l++)
*dst++ = c;
}
for(k = 1; k < screen_zoom; k++, dst += stride)
memcpy(dst, dst_ptr, row_bytes);
}
}
emu_redraw();
screen_reqdraw = 0;
}
static void
screen_update(void)
{
if(screen_vector)
uxn_eval(screen_vector);
if(!screen_used)
return;
if(screen_reqsize) {
static int size;
int length = screen_width * screen_height * screen_zoom * screen_zoom * sizeof(uint32_t);
screen_pixels = screen_request(screen_pixels, &size, length);
screen_reqsize = 0;
emu_resize();
}
if(screen_reqdraw)
screen_redraw();
}
static void
screen_deo_pixel(void)
{
screen_used = 1;
const int ctrl = dev[0x2e];
const int hi = ctrl & 0x40;
const int x = rX < 0 ? 0 : rX, y = rY < 0 ? 0 : rY;
const Uint8 mask = hi ? 0x3 : 0xc;
const Uint8 color = hi ? ((ctrl & 0x3) << 2) : (ctrl & 0x3);
if(x < screen_width && y < screen_height) {
if(ctrl & 0x80) {
const int x1 = (ctrl & 0x10) ? 8 : x + 8;
const int x2 = (ctrl & 0x10) ? x : screen_width;
const int y1 = (ctrl & 0x20) ? 8 : y + 8;
const int y2 = (ctrl & 0x20) ? y : screen_height;
const int hor = (x2 + 8) - x1;
const int ver = (y2 + 8) - y1;
Uint8 *row = &screen_layers[y1 * screen_wmar2 + x1];
Uint8 *end = row + ver * screen_wmar2;
for(; row < end; row += screen_wmar2) {
Uint8 *dst = row, *dst_end = row + hor;
while(dst < dst_end)
*dst = (*dst & mask) | color, dst++;
}
} else {
Uint8 *dst = &screen_layers[(y + 8) * screen_wmar2 + (x + 8)];
*dst = (*dst & mask) | color;
if(rMX) rX += ctrl & 0x10 ? -1 : 1;
if(rMY) rY += ctrl & 0x20 ? -1 : 1;
}
screen_reqdraw = 1;
}
}
static void
screen_deo_sprite(void)
{
screen_used = 1;
const int ctrl = dev[0x2f];
const int flipx = ctrl & 0x10, flipy = ctrl & 0x20;
const int dx = flipx ? -rDY : rDY, dy = flipy ? -rDX : rDX;
const int row_start = flipx ? 0 : 7, row_delta = flipx ? 1 : -1;
const int col_start = flipy ? 7 : 0, col_delta = flipy ? -1 : 1;
const int layer = ctrl & 0x40, layer_mask = layer ? 0x3 : 0xc;
const int is_2bpp = ctrl >> 7;
const int addr_incr = rMA << is_2bpp;
const int stride = screen_wmar2;
const int blend = ctrl & 0xf;
const int row_step = dy * stride;
const Uint8 opaque_mask = blend % 5;
const Uint8 *table = blend_lut[blend][layer >> 6];
int i, j, x = rX, y = rY;
int row_base = (y + 8) * stride;
for(i = 0; i <= rML; i++, x += dx, y += dy, rA = (rA + addr_incr) & 0xffff, row_base += row_step) {
if(x < -8 || y < -8 || x + 16 > stride || y + 16 > screen_hmar2) continue;
Uint8 *dst = screen_layers + row_base + x + 8;
const Uint8 *col = &ram[rA + col_start];
if(opaque_mask)
for(j = 0; j < 8; j++, dst += stride, col += col_delta) {
Uint8 *d = dst;
const int ch1 = *col, ch2 = is_2bpp ? (col[8] << 1) : 0;
int row = row_start;
for(int k = 0; k < 8; k++, d++, row += row_delta) {
const int color = ((ch1 >> row) & 1) | ((ch2 >> row) & 2);
*d = (*d & layer_mask) | table[color];
}
}
else
for(j = 0; j < 8; j++, dst += stride, col += col_delta) {
Uint8 *d = dst;
const int ch1 = *col, ch2 = is_2bpp ? (col[8] << 1) : 0;
int row = row_start;
for(int k = 0; k < 8; k++, d++, row += row_delta) {
const int color = ((ch1 >> row) & 1) | ((ch2 >> row) & 2);
if(color) *d = (*d & layer_mask) | table[color];
}
}
}
screen_reqdraw = 1;
if(rMX) rX += flipx ? -rDX : rDX;
if(rMY) rY += flipy ? -rDY : rDY;
}
static Uint8 screen_dei_rx(void) { dev[0x29] = (Uint16)rX; return rX >> 8; }
static Uint8 screen_dei_ry(void) { dev[0x2b] = (Uint16)rY; return rY >> 8; }
static Uint8 screen_dei_ra(void) { dev[0x2d] = rA; return rA >> 8; }
static void screen_deo_vector(void) { screen_used = 1; screen_vector = peek2(&dev[0x20]); }
static void screen_deo_width(void) { screen_used = 1; screen_resize(peek2(&dev[0x22]) & 0xfff, screen_height & 0xfff); }
static void screen_deo_height(void) { screen_used = 1; screen_resize(screen_width & 0xfff, peek2(&dev[0x24]) & 0xfff); }
static void screen_deo_auto(void) { rMX = dev[0x26] & 0x1, rMY = dev[0x26] & 0x2, rMA = (dev[0x26] & 0x4) << 1, rML = dev[0x26] >> 4, rDX = rMX << 3, rDY = rMY << 2; }
static void screen_deo_x(void) { rX = (Sint16)peek2(&dev[0x28]); }
static void screen_deo_y(void) { rY = (Sint16)peek2(&dev[0x2a]); }
static void screen_deo_addr(void) { rA = peek2(&dev[0x2c]); }
/*
@|Controller & Mouse ------------------------------------------------ */
static void
controller_down(Uint8 mask)
{
if(mask) {
dev[0x82] |= mask;
if(controller_vector)
uxn_eval(controller_vector);
}
}
static void
controller_up(Uint8 mask)
{
if(mask) {
dev[0x82] &= (~mask);
if(controller_vector)
uxn_eval(controller_vector);
}
}
static void
controller_key(Uint8 key)
{
if(key) {
dev[0x83] = key;
if(controller_vector)
uxn_eval(controller_vector);
dev[0x83] = 0;
}
}
static void controller_deo_vector(void) { controller_vector = peek2(&dev[0x80]); }
static void
mouse_down(Uint8 mask)
{
dev[0x96] |= mask;
if(mouse_vector)
uxn_eval(mouse_vector);
}
static void
mouse_up(Uint8 mask)
{
dev[0x96] &= (~mask);
if(mouse_vector)
uxn_eval(mouse_vector);
}
static void
mouse_pos(Uint16 x, Uint16 y)
{
poke2(&dev[0x92], x);
poke2(&dev[0x94], y);
if(mouse_vector)
uxn_eval(mouse_vector);
}
static void mouse_deo_vector(void) { mouse_vector = peek2(&dev[0x90]); }
/*
@|File -------------------------------------------------------------- */
typedef struct {
union {
FILE *f;
#ifndef _WIN32
DIR *dir;
#else
intptr_t dir;
#endif
} h;
char *filepath;
enum { IDLE,
FILE_READ,
FILE_WRITE,
DIR_READ,
DIR_WRITE } state;
} UxnFile;
static UxnFile ufs[2];
static inline unsigned int
put_text(Uint8 *dest, unsigned int *length, const char *text)
{
Uint8 *anchor = dest;
while(*text && *length) {
*dest = *text++, dest++;
*length = *length - 1;
}
*dest = 0;
return dest - anchor;
}
static inline unsigned int
put_size(Uint8 *dest, unsigned int *length, unsigned int len, unsigned int size)
{
unsigned int i;
for(i = 0, dest += len; i < len && *length; i++) {
*(--dest) = "0123456789abcdef"[(Uint8)(size & 0xf)];
size >>= 4;
*length = *length - 1;
}
return len;
}
static unsigned int
put_fill(Uint8 *dest, unsigned int *length, unsigned int len, char c)
{
unsigned int i;
for(i = 0; i < len && *length; i++) {
*dest++ = c;
*length = *length - 1;
}
return len;
}
static unsigned int
put_stat(Uint8 *dest, unsigned int *length, unsigned int len, unsigned int size, unsigned int err, unsigned int dir)
{
unsigned int max = 1 << (len << 2);
if(dir)
return put_fill(dest, length, len, '-');
else if(err)
return put_fill(dest, length, len, '!');
else if(size < max)
return put_size(dest, length, len, size);
return put_fill(dest, length, len, '?');
}
static unsigned int
put_statfile(Uint8 *dest, unsigned int *length, char *pathbuf, unsigned int prefix_len, unsigned int cap, const char *basename)
{
unsigned int err, dir;
struct stat st;
Uint8 *anchor = dest;
char *p = pathbuf + prefix_len, *end = pathbuf + cap - 1;
const char *b = basename;
while(*b && p < end)
*p++ = *b++;
*p = 0;
err = stat(pathbuf, &st);
dir = !err && S_ISDIR(st.st_mode);
dest += put_stat(dest, length, 4, err ? 0 : st.st_size, err, dir);
dest += put_text(dest, length, "\t");
dest += put_text(dest, length, basename);
dest += put_text(dest, length, dir ? "/\n" : "\n");
return dest - anchor;
}
#ifndef _WIN32
static unsigned int
put_fdir(Uint8 *dest, unsigned int *length, const char *filepath, DIR *dir)
{
static char pathbuf[0x200];
Uint8 *p = dest, *end = dest + *length - 1;
struct dirent *de;
unsigned int prefix_len = 0;
char c = '/';
const char *fp = filepath;
while(*fp && prefix_len < sizeof pathbuf - 1)
c = *fp++, pathbuf[prefix_len++] = c;
if(c != '/' && prefix_len < sizeof pathbuf - 1)
pathbuf[prefix_len++] = '/';
while((de = readdir(dir)) && p < end) {
const char *name = de->d_name;
if(name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2])))
continue;
p += put_statfile(p, length, pathbuf, prefix_len, sizeof pathbuf, name);
}
*p = 0;
return p - dest;
}
#else
static unsigned int
put_fdir_win(Uint8 *dest, unsigned int *length, const char *filepath)
{
static char pathbuf[0x200], search[0x208];
Uint8 *p = dest, *end = dest + *length - 1;
struct _finddata_t fd;
intptr_t handle;
unsigned int prefix_len = 0;
char c = '/';
const char *fp = filepath;
while(*fp && prefix_len < sizeof pathbuf - 1)
c = *fp++, pathbuf[prefix_len++] = c;
if(c != '/' && c != '\\' && prefix_len < sizeof pathbuf - 1)
pathbuf[prefix_len++] = '/';
pathbuf[prefix_len] = 0;
snprintf(search, sizeof(search), "%s*", pathbuf);
handle = _findfirst(search, &fd);
if(handle == -1) return 0;
do {
if(fd.name[0] == '.' && (!fd.name[1] || (fd.name[1] == '.' && !fd.name[2])))
continue;
if(p < end)
p += put_statfile(p, length, pathbuf, prefix_len, sizeof pathbuf, fd.name);
} while(_findnext(handle, &fd) == 0 && p < end);
_findclose(handle);
*p = 0;
return p - dest;
}
#endif
static unsigned int
is_dir_path(const char *p)
{
const char *end = p;
while(*end) end++;
return end > p && (end[-1] == '/' || end[-1] == '\\');
}
static unsigned int
is_dir_real(const char *p)
{
struct stat st;
return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
static unsigned int
file_write_dir(const char *p)
{
static char buf[0x200];
char *s = buf, *end = buf + sizeof buf - 1;
unsigned int ok = 1;
while(*p && ok && s < end) {
*s++ = *p;
if(*p == '/' || *p == '\\') {
char sep = *p;
s[-1] = '\0';
ok = is_dir_real(buf) || mkdir(buf, 0755) == 0;
s[-1] = sep;
}
p++;
}
return ok && !*p;
}
static void
file_reset(unsigned int id)
{
switch(ufs[id].state) {
case FILE_READ:
case FILE_WRITE: fclose(ufs[id].h.f); break;
#ifndef _WIN32
case DIR_READ: closedir(ufs[id].h.dir); break;
#endif
default: break;
}
ufs[id].state = IDLE;
}
static unsigned int
file_open(unsigned int id, unsigned int want_write, Uint8 flags)
{
UxnFile *u = &ufs[id];
struct stat st;
if(want_write) {
if(u->state == FILE_WRITE || u->state == DIR_WRITE)
return 1;
file_reset(id);
file_write_dir(u->filepath);
if(is_dir_path(u->filepath)) {
u->state = is_dir_real(u->filepath) ? DIR_WRITE : IDLE;
} else if((u->h.f = fopen(u->filepath, (flags & 0x01) ? "ab" : "wb"))) {
u->state = FILE_WRITE;
}
} else {
if(u->state == FILE_READ || u->state == DIR_READ)
return 1;
file_reset(id);
if(stat(u->filepath, &st) == 0 && S_ISDIR(st.st_mode)) {
#ifndef _WIN32
if((u->h.dir = opendir(u->filepath)))
u->state = DIR_READ;
#else
u->state = DIR_READ;
#endif
} else if((u->h.f = fopen(u->filepath, "rb"))) {
u->state = FILE_READ;
}
}
return u->state != IDLE;
}
static unsigned int
file_init(unsigned int id, Uint16 addr)
{
file_reset(id);
ufs[id].filepath = (char *)&ram[addr];
return 0;
}
static unsigned int
file_read(unsigned int id, Uint16 addr, unsigned int len)
{
void *dest = &ram[addr];
unsigned int n = 0, length = len;
if(ufs[id].filepath == 0)
return 0;
if(addr + len > 0x10000)
length = 0x10000 - addr;
if(!file_open(id, 0, 0))
return 0;
if(ufs[id].state == FILE_READ)
n = fread(dest, 1, length, ufs[id].h.f);
else {
#ifndef _WIN32
n = put_fdir(dest, &length, ufs[id].filepath, ufs[id].h.dir);
#else
n = put_fdir_win(dest, &length, ufs[id].filepath);
file_reset(id);
#endif
}
if(len > 0 && n == 0) file_reset(id);
return n;
}
static unsigned int
file_write(unsigned int id, Uint16 addr, unsigned int len, Uint8 flags)
{
if(ufs[id].filepath == 0)
return 0;
if(addr + len > 0x10000)
len = 0x10000 - addr;
if(!file_open(id, 1, flags))
return 0;
if(ufs[id].state == FILE_WRITE) {
unsigned int ret = fwrite(&ram[addr], 1, len, ufs[id].h.f);
return (ret > 0 && fflush(ufs[id].h.f) != 0) ? 0 : ret;
}
return is_dir_real(ufs[id].filepath);
}
static unsigned int
file_stat(unsigned int id, Uint16 addr, unsigned int len)
{
unsigned int err, dir;
unsigned int length = len;
struct stat st;
if(ufs[id].filepath == 0)
return 0;
if(addr + len > 0x10000)
len = 0x10000 - addr;
err = stat(ufs[id].filepath, &st);
dir = !err && S_ISDIR(st.st_mode);
return put_stat(&ram[addr], &length, len, err ? 0 : st.st_size, err, dir);
}
static unsigned int
file_delete(unsigned int id)
{
if(ufs[id].filepath == 0)
return 0;
return !unlink(ufs[id].filepath);
}
static void filea_deo_stat(void) { poke2(&dev[0xa2], file_stat(0, peek2(&dev[0xa4]), rL1)); }
static void filea_deo_delete(void) { poke2(&dev[0xa2], file_delete(0)); }
static void filea_deo_name(void) { poke2(&dev[0xa2], file_init(0, peek2(&dev[0xa8]))); }
static void filea_deo_length(void) { rL1 = peek2(&dev[0xaa]); }
static void filea_deo_read(void) { poke2(&dev[0xa2], file_read(0, peek2(&dev[0xac]), rL1)); }
static void filea_deo_write(void) { poke2(&dev[0xa2], file_write(0, peek2(&dev[0xae]), rL1, dev[0xa7])); }
static void fileb_deo_stat(void) { poke2(&dev[0xb2], file_stat(1, peek2(&dev[0xb4]), rL2)); }
static void fileb_deo_delete(void) { poke2(&dev[0xb2], file_delete(1)); }
static void fileb_deo_name(void) { poke2(&dev[0xb2], file_init(1, peek2(&dev[0xb8]))); }
static void fileb_deo_length(void) { rL2 = peek2(&dev[0xba]); }
static void fileb_deo_read(void) { poke2(&dev[0xb2], file_read(1, peek2(&dev[0xbc]), rL2)); }
static void fileb_deo_write(void) { poke2(&dev[0xb2], file_write(1, peek2(&dev[0xbe]), rL2, dev[0xb7])); }
/*
@|Datetime ---------------------------------------------------------- */
static int datetime_busy;
static time_t datetime_seconds;
static struct tm *datetime_t, datetime_zt = {0};
static void
datetime_update(void)
{
if(!datetime_busy) {
datetime_seconds = time(NULL);
datetime_t = localtime(&datetime_seconds);
if(datetime_t == NULL)
datetime_t = &datetime_zt;
datetime_busy = 1;
}
}
static Uint8 datetime_dei_y(void) {
datetime_update();
const int v = (datetime_t->tm_year + 1900);
dev[0xc1] = v;
return v >> 8; }
static Uint8 datetime_dei_mon(void) { datetime_update(); return datetime_t->tm_mon; }
static Uint8 datetime_dei_day(void) { datetime_update(); return datetime_t->tm_mday; }
static Uint8 datetime_dei_hou(void) { datetime_update(); return datetime_t->tm_hour; }
static Uint8 datetime_dei_min(void) { datetime_update(); return datetime_t->tm_min; }
static Uint8 datetime_dei_sec(void) { datetime_update(); return datetime_t->tm_sec; }
static Uint8 datetime_dei_wday(void) { datetime_update(); return datetime_t->tm_wday; }
static Uint8 datetime_dei_yday(void) {
datetime_update();
const int v = datetime_t->tm_yday;
dev[0xc9] = v;
return v >> 8; }
static Uint8 datetime_dei_dst(void) { datetime_update(); return datetime_t->tm_isdst; }
/*
@|Core -------------------------------------------------------------- */
static const dei_handler dei_handlers[256] = {
[0x04] = system_dei_wst,
[0x05] = system_dei_rst,
[0x15] = console_dei_childlive,
[0x16] = console_dei_childexit,
[0x28] = screen_dei_rx,
[0x2a] = screen_dei_ry,
[0x2c] = screen_dei_ra,
[0x32] = audio0_dei_pos,
[0x34] = audio0_dei_vu,
[0x42] = audio1_dei_pos,
[0x44] = audio1_dei_vu,
[0x52] = audio2_dei_pos,
[0x54] = audio2_dei_vu,
[0x62] = audio3_dei_pos,
[0x64] = audio3_dei_vu,
[0xc0] = datetime_dei_y,
[0xc2] = datetime_dei_mon,
[0xc3] = datetime_dei_day,
[0xc4] = datetime_dei_hou,
[0xc5] = datetime_dei_min,
[0xc6] = datetime_dei_sec,
[0xc7] = datetime_dei_wday,
[0xc8] = datetime_dei_yday,
[0xca] = datetime_dei_dst};
static const deo_handler deo_handlers[256] = {
[0x03] = system_deo_expansion,
[0x04] = system_deo_wst,
[0x05] = system_deo_rst,
[0x09] = system_deo_colorize,
[0x0b] = system_deo_colorize,
[0x0d] = system_deo_colorize,
[0x0e] = system_deo_print,
[0x11] = console_deo_vector,
[0x18] = console_deo_stdout,
[0x19] = console_deo_stderr,
[0x1a] = console_deo_proc,
[0x1b] = console_deo_debug2,
[0x1f] = console_deo_fork,
[0x21] = screen_deo_vector,
[0x23] = screen_deo_width,
[0x25] = screen_deo_height,
[0x26] = screen_deo_auto,
[0x29] = screen_deo_x,
[0x2b] = screen_deo_y,
[0x2d] = screen_deo_addr,
[0x2e] = screen_deo_pixel,
[0x2f] = screen_deo_sprite,
[0x3f] = audio0_deo_pitch,
[0x4f] = audio1_deo_pitch,
[0x5f] = audio2_deo_pitch,
[0x6f] = audio3_deo_pitch,
[0x81] = controller_deo_vector,
[0x91] = mouse_deo_vector,
[0xa5] = filea_deo_stat,
[0xa6] = filea_deo_delete,
[0xa9] = filea_deo_name,
[0xab] = filea_deo_length,
[0xad] = filea_deo_read,
[0xaf] = filea_deo_write,
[0xb5] = fileb_deo_stat,
[0xb6] = fileb_deo_delete,
[0xb9] = fileb_deo_name,
[0xbb] = fileb_deo_length,
[0xbd] = fileb_deo_read,
[0xbf] = fileb_deo_write};
static inline Uint8
emu_dei(const Uint8 port)
{
dei_handler h = dei_handlers[port];
return h ? h() : dev[port];
}
static inline void
emu_deo(const Uint8 port, const Uint8 value)
{
deo_handler h = deo_handlers[port];
dev[port] = value;
if(h) h();
}
/* clang-format off */
/*
@|Uxn --------------------------------------------------------------- */
#define Lb(o)       stk[r][(Uint8)(_ptr[r]-o)]
#define Lx(m,o,o2)  m ? Lb(o2) << 8 | Lb(o2+1) : Lb(o)
#define Pb(s,v)     stk[s][_ptr[s]++] = v;
#define Px(m,s,v)   if(m) {const int t=(v);Pb(s,t>>8) Pb(s,t)} else Pb(s,v)
#define Lda(m,u,o)  Pb(r,_ram[o]) if(m) Pb(r,_ram[(u)(o+1)])
#define Sta(u,o,v)  if(d) _ram[o]=v>>8, _ram[(u)(o+1)]=v; else _ram[o]=v;
#define MUTE        (void)x;(void)y;(void)z;(void)r;(void)d;

#define OP(opc,X,Y,Z,k1,k2,P) \
	case opc|0x00: { const int d=0,r=0,x=X,y=Y,z=Z; _ptr[r]-=d?k2:k1; P MUTE } break; \
	case opc|0x20: { const int d=1,r=0,x=X,y=Y,z=Z; _ptr[r]-=d?k2:k1; P MUTE } break; \
	case opc|0x40: { const int d=0,r=1,x=X,y=Y,z=Z; _ptr[r]-=d?k2:k1; P MUTE } break; \
	case opc|0x60: { const int d=1,r=1,x=X,y=Y,z=Z; _ptr[r]-=d?k2:k1; P MUTE } break; \
	case opc|0x80: { const int d=0,r=0,x=X,y=Y,z=Z; P MUTE } break; \
	case opc|0xa0: { const int d=1,r=0,x=X,y=Y,z=Z; P MUTE } break; \
	case opc|0xc0: { const int d=0,r=1,x=X,y=Y,z=Z; P MUTE } break; \
	case opc|0xe0: { const int d=1,r=1,x=X,y=Y,z=Z; P MUTE } break;

static unsigned int
uxn_eval(Uint16 vector)
{
	Uint16 pc = vector;
	Uint8 *const _ram = ram, _ptr[2] = {ptr[0], ptr[1]};
	for(;;)
	switch(_ram[pc++]) {
	/* BRK */ case 0x00: ptr[0] = _ptr[0], ptr[1] = _ptr[1]; return 1;
	/* JCI */ case 0x20: { const Uint16 a=_ram[pc]<<8|_ram[(Uint16)(pc+1)]; pc+=2; if(stk[0][--_ptr[0]]) pc+=a; } break;
	/* JMI */ case 0x40: { const Uint16 a=_ram[pc]<<8|_ram[(Uint16)(pc+1)]; pc+=2+a; } break;
	/* JSI */ case 0x60: { const Uint16 a=_ram[pc]<<8|_ram[(Uint16)(pc+1)]; pc+=2; Px(1,1,pc); pc+=a; } break;
	/* LIT */ case 0x80: { const Uint8 r=0; Lda(0,Uint16,pc); pc+=1; } break;
	/* LI2 */ case 0xa0: { const Uint8 r=0; Lda(1,Uint16,pc); pc+=2; } break;
	/* LIr */ case 0xc0: { const Uint8 r=1; Lda(0,Uint16,pc); pc+=1; } break;
	/* L2r */ case 0xe0: { const Uint8 r=1; Lda(1,Uint16,pc); pc+=2; } break;
	/* INC */ OP(0x01, Lx(d,1,2), 0,         0,1,2, Px(d,r,x+1))
	/* POP */ OP(0x02, 0,         0,         0,1,2, {})
	/* NIP */ OP(0x03, Lx(d,1,2), 0,         0,2,4, Px(d,r,x))
	/* SWP */ OP(0x04, Lx(d,1,2), Lx(d,2,4), 0,2,4, Px(d,r,x) Px(d,r,y))
	/* ROT */ OP(0x05, Lx(d,1,2), Lx(d,2,4), Lx(d,3,6),3,6, Px(d,r,y) Px(d,r,x) Px(d,r,z))
	/* DUP */ OP(0x06, Lx(d,1,2), 0,         0,1,2, Px(d,r,x) Px(d,r,x))
	/* OVR */ OP(0x07, Lx(d,1,2), Lx(d,2,4), 0,2,4, Px(d,r,y) Px(d,r,x) Px(d,r,y))
	/* EQU */ OP(0x08, Lx(d,1,2), Lx(d,2,4), 0,2,4, Pb(r,x==y))
	/* NEQ */ OP(0x09, Lx(d,1,2), Lx(d,2,4), 0,2,4, Pb(r,y!=x))
	/* GTH */ OP(0x0a, Lx(d,1,2), Lx(d,2,4), 0,2,4, Pb(r,y>x))
	/* LTH */ OP(0x0b, Lx(d,1,2), Lx(d,2,4), 0,2,4, Pb(r,y<x))
	/* JMP */ OP(0x0c, Lx(d,1,2), 0,         0,1,2, pc=d?x:pc+(Sint8)x;)
	/* JCN */ OP(0x0d, Lx(d,1,2), Lb((d+2)), 0,2,3, if(y) pc=d?x:pc+(Sint8)x;)
	/* JSR */ OP(0x0e, Lx(d,1,2), 0,         0,1,2, Px(1,!r,pc) pc=d?x:pc+(Sint8)x;)
	/* STH */ OP(0x0f, Lx(d,1,2), 0,         0,1,2, Px(d,!r,x))
	/* LDZ */ OP(0x10, Lx(0,1,1), 0,         0,1,1, Lda(d,Uint8,x))
	/* STZ */ OP(0x11, Lx(0,1,1), Lx(d,2,3), 0,2,3, Sta(Uint8,x,y))
	/* LDR */ OP(0x12, Lx(0,1,1), 0,         0,1,1, Uint16 t=pc+(Sint8)x; Lda(d,Uint16,t))
	/* STR */ OP(0x13, Lx(0,1,1), Lx(d,2,3), 0,2,3, Uint16 t=pc+(Sint8)x; Sta(Uint16,t,y))
	/* LDA */ OP(0x14, Lx(1,2,2), 0,         0,2,2, Lda(d,Uint16,x))
	/* STA */ OP(0x15, Lx(1,2,2), Lx(d,3,4), 0,3,4, Sta(Uint16,x,y))
	/* DEI */ OP(0x16, Lx(0,1,1), 0,         0,1,1, Pb(r,emu_dei(x)) if(d) Pb(r,dev[(x+d)&0xff]))
	/* DEO */ OP(0x17, Lx(0,1,1), Lx(d,2,3), 0,2,3, if(d) dev[x]=y>>8; emu_deo(x+d,y);)
	/* ADD */ OP(0x18, Lx(d,1,2), Lx(d,2,4), 0,2,4, Px(d,r,y+x))
	/* SUB */ OP(0x19, Lx(d,1,2), Lx(d,2,4), 0,2,4, Px(d,r,y-x))
	/* MUL */ OP(0x1a, Lx(d,1,2), Lx(d,2,4), 0,2,4, Px(d,r,y*x))
	/* DIV */ OP(0x1b, Lx(d,1,2), Lx(d,2,4), 0,2,4, Px(d,r,x?y/x:0))
	/* AND */ OP(0x1c, Lx(d,1,2), Lx(d,2,4), 0,2,4, Px(d,r,y&x))
	/* ORA */ OP(0x1d, Lx(d,1,2), Lx(d,2,4), 0,2,4, Px(d,r,y|x))
	/* EOR */ OP(0x1e, Lx(d,1,2), Lx(d,2,4), 0,2,4, Px(d,r,y^x))
	/* SFT */ OP(0x1f, Lx(0,1,1), Lx(d,2,3), 0,2,3, Px(d,r,(y>>(x&0xf))<<(x>>4)))
	}
	return 0;
}

/* clang-format on */
/*
@|Fenster Backend & Headless Loop ----------------------------------- */
static struct fenster f = {
.title = "uxn-fenster",
.width = WIDTH,
.height = HEIGHT,
};
static int fenster_opened = 0;
void
emu_resize(void)
{
if(!screen_used || !screen_pixels) return;
const int width = screen_width * screen_zoom;
const int height = screen_height * screen_zoom;
if(fenster_opened && (f.width != width || f.height != height)) {
fenster_close(&f);
fenster_opened = 0;
}
f.width = width;
f.height = height;
f.buf = screen_pixels;
if(!fenster_opened) {
if(fenster_open(&f) != 0) {
fprintf(stderr, "Fenster: failed to open window\n");
exit(1);
}
fenster_opened = 1;
}
}
void
emu_redraw(void)
{
if(fenster_opened)
f.buf = screen_pixels;
}
static void
emu_restart(unsigned int soft)
{
system_reboot(soft);
screen_width = screen_height = 0;
screen_resize(WIDTH, HEIGHT);
uxn_eval(0x100);
}
static void
emu_screenshot(void)
{
FILE *fp;
char filename[] = "_00x00.chr";
unsigned int length = 4;
int tx, ty, row, col, tw = screen_width / 8, th = screen_height / 8;
put_size((Uint8 *)filename + 1, &length, 2, tw);
put_size((Uint8 *)filename + 4, &length, 2, th);
fp = fopen(filename, "wb");
if(fp) {
for(ty = 0; ty < th; ty++) {
for(tx = 0; tx < tw; tx++) {
Uint8 tile[16];
for(row = 0; row < 8; row++) {
const Uint8 *src = &screen_layers[(ty * 8 + row + 8) * screen_wmar2 + (tx * 8 + 8)];
Uint8 b1 = 0, b2 = 0;
for(col = 0; col < 8; col++) {
Uint8 px = src[col];
b1 |= ((px & 0x1) << (7 - col)), b2 |= (((px >> 1) & 0x1) << (7 - col));
}
tile[row] = b1, tile[row + 8] = b2;
}
fwrite(tile, 1, 16, fp);
}
}
fclose(fp);
}
}
static Uint8
get_button(int key)
{
for(int i = 0; custom_keymap[i].fenster_key != 0; i++) {
if(custom_keymap[i].fenster_key == key)
return custom_keymap[i].button_mask;
}
return 0x00;
}
static Uint8
translate_ascii(int key, int shift)
{
if(key == 8 || key == 9 || key == 10 || key == 27 || key == 127)
return (Uint8)key;
if(key >= 'A' && key <= 'Z')
return (Uint8)(shift ? key : key + 32);
if(key >= 32 && key <= 126) {
if(!shift) return (Uint8)key;
switch(key) {
case '1': return '!'; case '2': return '@'; case '3': return '#';
case '4': return '$'; case '5': return '%'; case '6': return '^';
case '7': return '&'; case '8': return '*'; case '9': return '(';
case '0': return ')'; case '-': return '_'; case '=': return '+';
case '[': return '{'; case ']': return '}'; case '\\': return '|';
case ';': return ':'; case '\'': return '"'; case ',': return '<';
case '.': return '>'; case '/': return '?'; case '`': return '~';
}
return (Uint8)key;
}
return 0;
}
#ifndef _WIN32
static void
terminal_key(int key, int modifiers)
{
	if(terminal_active()) {
		Uint8 ascii = translate_ascii(key, modifiers & 2);
		if((modifiers & 1) && key >= 'A' && key <= 'Z')
			ascii = key - 'A' + 1;
		if(ascii)
			controller_key(ascii);
	}
}
#endif

static int
emu_init(void)
{
if(screen_used) {
screen_update();
return fenster_opened;
}
return 1;
}
static void
emu_run(void)
{
int prev_keys[256] = {0};
int prev_x = -1, prev_y = -1;
Uint8 active_mouse_mask = 0x00;
while(!dev[0x0f]) {
int64_t frame_start = fenster_time();
if(fenster_opened) {
if(fenster_loop(&f) != 0) {
dev[0x0f] = 0x80;
break;
}
}
console_drain_stdin();
if(dev[0x0f]) break;
terminal_poll();
if(dev[0x0f]) break;
audio_pump();
audio_update_vectors();
if(dev[0x0f]) break;
if(fenster_opened) {
int shift = !!(f.mod & 2);
f.keys[25] = shift;
f.keys[26] = !!(f.mod & 1);
f.keys[28] = !!(f.mod & 4);
for(int k = 0; k < 256; k++) {
if(f.keys[k] && !prev_keys[k]) {
switch(k) {
case 112: screen_zoom = (screen_zoom % 3) + 1, screen_reqsize = screen_reqdraw = 1; break;
case 113: emu_deo(0xe, 0x1); break;
case 115: console_close(), emu_restart(0); break;
case 116: console_close(), emu_restart(1); break;
case 117: emu_deo(0xe, 0x2); break;
}
controller_down(get_button(k));
if(!terminal_pending() && k != 25 && k != 26 && k != 28)
controller_key(translate_ascii(k, shift));
} else if(!f.keys[k] && prev_keys[k]) {
controller_up(get_button(k));
}
prev_keys[k] = f.keys[k];
}
int mx = f.x / screen_zoom;
int my = f.y / screen_zoom;
if(mx != prev_x || my != prev_y) {
mouse_pos(mx, my);
prev_x = mx;
prev_y = my;
}
/* Mouse clicks with Right-Click (Alt+Click) & Middle-Click (Ctrl+Alt+Click) emulation */
if(f.mouse && !active_mouse_mask) {
if(f.keys[26] && f.keys[28])
active_mouse_mask = 0x04; /* Middle-click */
else if(f.keys[right_click_mod_key])
active_mouse_mask = 0x02; /* Right-click */
else
active_mouse_mask = 0x01; /* Left-click */
mouse_down(active_mouse_mask);
} else if(!f.mouse && active_mouse_mask) {
mouse_up(active_mouse_mask);
active_mouse_mask = 0x00;
}
} else if(!screen_used) {
if(!console_vector && !audio_used)
break;
if(stdin_eof && stdin_head == stdin_tail && !audio_used && !screen_vector && !terminal_pending())
break;
}
screen_update();
datetime_busy = 0;
int64_t elapsed = fenster_time() - frame_start;
if(elapsed < 16)
fenster_sleep(16 - elapsed);
}
if(fenster_opened)
fenster_close(&f);
console_close();
}
int
main(int argc, char **argv)
{
int i = 1;
const char *explicit_cfg = NULL;
/* First pass for -c / --config so CLI zoom flags can still override cfg */
for(int j = 1; j < argc; j++) {
if((strcmp(argv[j], "-c") == 0 || strcmp(argv[j], "--config") == 0) && j + 1 < argc) {
explicit_cfg = argv[j + 1];
break;
}
}
config_load_defaults(explicit_cfg);
/* Parse CLI flags before ROM path */
while(i < argc && argv[i][0] == '-') {
if(strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
return !fprintf(stdout, "%s - Varvara Emulator (Fenster + Audio + Headless), 2026.\n", argv[0]);
} else if((strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "--config") == 0) && i + 1 < argc) {
i++; /* Already loaded */
} else if(strcmp(argv[i], "-1x") == 0) {
screen_zoom = 1;
} else if(strcmp(argv[i], "-2x") == 0) {
screen_zoom = 2;
} else if(strcmp(argv[i], "-3x") == 0) {
screen_zoom = 3;
} else if((strcmp(argv[i], "-z") == 0 || strcmp(argv[i], "--zoom") == 0) && i + 1 < argc) {
int z = atoi(argv[++i]);
if(z >= 1 && z <= 8) screen_zoom = z;
} else {
fprintf(stderr, "Unknown option: %s\n", argv[i]);
return 1;
}
i++;
}
if(i >= argc)
return !fprintf(stdout, "usage: %s [-v] [-c file.cfg] [-1x|-2x|-3x|-z N] file.rom [args..]\n", argv[0]);
char *rom_path = argv[i++];
if(!system_boot(rom_path, i < argc))
{ fprintf(stderr, "Could not load %s.\n", rom_path); return 1; }
atexit(console_close);
#ifndef _WIN32
f.keydown = terminal_key;
#endif
audio_init();
screen_resize(WIDTH, HEIGHT);
if(uxn_eval(0x100) && console_vector) {
for(; i < argc; i++) {
char *p = argv[i];
while(*p)
console_input(*p++, CONSOLE_ARG);
console_input('\n', i == argc - 1 ? CONSOLE_END : CONSOLE_EOA);
}
}
if(!dev[0x0f]) {
if(!emu_init()) {
audio_close();
return !fprintf(stdout, "Could not initialize %s.\n", argv[0]);
}
stdin_start();
screen_update();
emu_run();
stdin_stop();
}
audio_close();
return dev[0x0f] & 0x7f;
}
