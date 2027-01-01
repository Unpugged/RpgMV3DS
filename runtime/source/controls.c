/* Button mapping (see controls.h). */
#include "controls.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "host.h"
#include "log.h"
#include "savepath.h"

#define CONTROLS_DIR "sdmc:/rpgcia/controls"

/* ---------------------------------------------------------------- tables */

static const struct { const char *id, *name, *brief; u32 key; } buttons[BTN_COUNT] =
{
	[BTN_A] = { "A", "A", "A", KEY_A }, [BTN_B] = { "B", "B", "B", KEY_B },
	[BTN_X] = { "X", "X", "X", KEY_X }, [BTN_Y] = { "Y", "Y", "Y", KEY_Y },
	[BTN_L] = { "L", "L", "L", KEY_L }, [BTN_R] = { "R", "R", "R", KEY_R },
	[BTN_ZL] = { "ZL", "ZL", "ZL", KEY_ZL }, [BTN_ZR] = { "ZR", "ZR", "ZR", KEY_ZR },
	[BTN_START] = { "START", "START", "Sta", KEY_START }, [BTN_SELECT] = { "SELECT", "SELECT", "Sel", KEY_SELECT },
	[BTN_DUP] = { "DUP", "D-Pad up", "D", KEY_DUP }, [BTN_DDOWN] = { "DDOWN", "D-Pad down", "D", KEY_DDOWN },
	[BTN_DLEFT] = { "DLEFT", "D-Pad left", "D", KEY_DLEFT }, [BTN_DRIGHT] = { "DRIGHT", "D-Pad right", "D", KEY_DRIGHT },
	[BTN_CUP] = { "CIRCLEUP", "Circle Pad up", "O", KEY_CPAD_UP }, [BTN_CDOWN] = { "CIRCLEDOWN", "Circle Pad down", "O", KEY_CPAD_DOWN },
	[BTN_CLEFT] = { "CIRCLELEFT", "Circle Pad left", "O", KEY_CPAD_LEFT }, [BTN_CRIGHT] = { "CIRCLERIGHT", "Circle Pad right", "O", KEY_CPAD_RIGHT },
	[BTN_SUP] = { "CSTICKUP", "C-Stick up", "C", KEY_CSTICK_UP }, [BTN_SDOWN] = { "CSTICKDOWN", "C-Stick down", "C", KEY_CSTICK_DOWN },
	[BTN_SLEFT] = { "CSTICKLEFT", "C-Stick left", "C", KEY_CSTICK_LEFT }, [BTN_SRIGHT] = { "CSTICKRIGHT", "C-Stick right", "C", KEY_CSTICK_RIGHT },
};

static const struct { const char *id, *name; u16 bit; } xbox[XB_COUNT] =
{
	[XB_A] = { "A", "A", 0x1000 }, [XB_B] = { "B", "B", 0x2000 }, [XB_X] = { "X", "X", 0x4000 }, [XB_Y] = { "Y", "Y", 0x8000 },
	[XB_LB] = { "LB", "Left bumper (LB)", 0x0100 }, [XB_RB] = { "RB", "Right bumper (RB)", 0x0200 },
	[XB_LT] = { "LT", "Left trigger (LT)", 0 }, [XB_RT] = { "RT", "Right trigger (RT)", 0 },
	[XB_BACK] = { "BACK", "Back / View", 0x0020 }, [XB_START] = { "START", "Start / Menu", 0x0010 },
	[XB_LS] = { "LS", "Left stick click", 0x0040 }, [XB_RS] = { "RS", "Right stick click", 0x0080 },
	[XB_DUP] = { "DUP", "D-pad up", 0x0001 }, [XB_DDOWN] = { "DDOWN", "D-pad down", 0x0002 },
	[XB_DLEFT] = { "DLEFT", "D-pad left", 0x0004 }, [XB_DRIGHT] = { "DRIGHT", "D-pad right", 0x0008 },
	[XB_LUP] = { "LSUP", "Left stick up", 0 }, [XB_LDOWN] = { "LSDOWN", "Left stick down", 0 },
	[XB_LLEFT] = { "LSLEFT", "Left stick left", 0 }, [XB_LRIGHT] = { "LSRIGHT", "Left stick right", 0 },
	[XB_RUP] = { "RSUP", "Right stick up", 0 }, [XB_RDOWN] = { "RSDOWN", "Right stick down", 0 },
	[XB_RLEFT] = { "RSLEFT", "Right stick left", 0 }, [XB_RRIGHT] = { "RSRIGHT", "Right stick right", 0 },
};

/* Main page: 15 keys (60 quarters) wide, 6 rows. Second page: 10 keys wide, 5 rows. */
const KeyDef control_keys[] =
{
	{ "ESC", "Esc", "Escape", 0x1B, 0, 0, 0, 0, 5 },
	{ "F1", "F1", NULL, 0x70, 0, 0, 7, 0, 4 }, { "F2", "F2", NULL, 0x71, 0, 0, 11, 0, 4 },
	{ "F3", "F3", NULL, 0x72, 0, 0, 15, 0, 4 }, { "F4", "F4", NULL, 0x73, 0, 0, 19, 0, 4 },
	{ "F5", "F5", NULL, 0x74, 0, 0, 25, 0, 4 }, { "F6", "F6", NULL, 0x75, 0, 0, 29, 0, 4 },
	{ "F7", "F7", NULL, 0x76, 0, 0, 33, 0, 4 }, { "F8", "F8", NULL, 0x77, 0, 0, 37, 0, 4 },
	{ "F9", "F9", NULL, 0x78, 0, 0, 44, 0, 4 }, { "F10", "F10", NULL, 0x79, 0, 0, 48, 0, 4 },
	{ "F11", "F11", NULL, 0x7A, 0, 0, 52, 0, 4 }, { "F12", "F12", NULL, 0x7B, 0, 0, 56, 0, 4 },

	{ "GRAVE", "`", "` (backquote)", 0xC0, 0, 0, 0, 1, 4 },
	{ "1", "1", NULL, 0x31, 0, 0, 4, 1, 4 }, { "2", "2", NULL, 0x32, 0, 0, 8, 1, 4 },
	{ "3", "3", NULL, 0x33, 0, 0, 12, 1, 4 }, { "4", "4", NULL, 0x34, 0, 0, 16, 1, 4 },
	{ "5", "5", NULL, 0x35, 0, 0, 20, 1, 4 }, { "6", "6", NULL, 0x36, 0, 0, 24, 1, 4 },
	{ "7", "7", NULL, 0x37, 0, 0, 28, 1, 4 }, { "8", "8", NULL, 0x38, 0, 0, 32, 1, 4 },
	{ "9", "9", NULL, 0x39, 0, 0, 36, 1, 4 }, { "0", "0", NULL, 0x30, 0, 0, 40, 1, 4 },
	{ "MINUS", "-", "- (minus)", 0xBD, 0, 0, 44, 1, 4 }, { "EQUALS", "=", "= (equals)", 0xBB, 0, 0, 48, 1, 4 },
	{ "BACKSPACE", "Back", "Backspace", 0x08, 0, 0, 52, 1, 8 },

	{ "TAB", "Tab", NULL, 0x09, 0, 0, 0, 2, 6 },
	{ "Q", "Q", NULL, 'Q', 0, 0, 6, 2, 4 }, { "W", "W", NULL, 'W', 0, 0, 10, 2, 4 },
	{ "E", "E", NULL, 'E', 0, 0, 14, 2, 4 }, { "R", "R", NULL, 'R', 0, 0, 18, 2, 4 },
	{ "T", "T", NULL, 'T', 0, 0, 22, 2, 4 }, { "Y", "Y", NULL, 'Y', 0, 0, 26, 2, 4 },
	{ "U", "U", NULL, 'U', 0, 0, 30, 2, 4 }, { "I", "I", NULL, 'I', 0, 0, 34, 2, 4 },
	{ "O", "O", NULL, 'O', 0, 0, 38, 2, 4 }, { "P", "P", NULL, 'P', 0, 0, 42, 2, 4 },
	{ "LBRACKET", "[", NULL, 0xDB, 0, 0, 46, 2, 4 }, { "RBRACKET", "]", NULL, 0xDD, 0, 0, 50, 2, 4 },
	{ "BACKSLASH", "\\", "\\ (backslash)", 0xDC, 0, 0, 54, 2, 6 },

	{ "CAPS", "Caps", "Caps Lock", 0x14, 0, 0, 0, 3, 7 },
	{ "A", "A", NULL, 'A', 0, 0, 7, 3, 4 }, { "S", "S", NULL, 'S', 0, 0, 11, 3, 4 },
	{ "D", "D", NULL, 'D', 0, 0, 15, 3, 4 }, { "F", "F", NULL, 'F', 0, 0, 19, 3, 4 },
	{ "G", "G", NULL, 'G', 0, 0, 23, 3, 4 }, { "H", "H", NULL, 'H', 0, 0, 27, 3, 4 },
	{ "J", "J", NULL, 'J', 0, 0, 31, 3, 4 }, { "K", "K", NULL, 'K', 0, 0, 35, 3, 4 },
	{ "L", "L", NULL, 'L', 0, 0, 39, 3, 4 }, { "SEMICOLON", ";", "; (semicolon)", 0xBA, 0, 0, 43, 3, 4 },
	{ "QUOTE", "'", "' (quote)", 0xDE, 0, 0, 47, 3, 4 }, { "ENTER", "Enter", NULL, 0x0D, 0, 0, 51, 3, 9 },

	{ "SHIFT", "Shift", NULL, 0x10, 0xA0, 0, 0, 4, 8 },
	{ "Z", "Z", NULL, 'Z', 0, 0, 8, 4, 4 }, { "X", "X", NULL, 'X', 0, 0, 12, 4, 4 },
	{ "C", "C", NULL, 'C', 0, 0, 16, 4, 4 }, { "V", "V", NULL, 'V', 0, 0, 20, 4, 4 },
	{ "B", "B", NULL, 'B', 0, 0, 24, 4, 4 }, { "N", "N", NULL, 'N', 0, 0, 28, 4, 4 },
	{ "M", "M", NULL, 'M', 0, 0, 32, 4, 4 }, { "COMMA", ",", ", (comma)", 0xBC, 0, 0, 36, 4, 4 },
	{ "PERIOD", ".", ". (period)", 0xBE, 0, 0, 40, 4, 4 }, { "SLASH", "/", NULL, 0xBF, 0, 0, 44, 4, 4 },
	{ "PAGEUP", "PgU", "Page Up", 0x21, 0, 0, 48, 4, 4 }, { "UP", "^", "Up arrow", 0x26, 0, 0, 52, 4, 4 },
	{ "PAGEDOWN", "PgD", "Page Down", 0x22, 0, 0, 56, 4, 4 },

	{ "CTRL", "Ctrl", NULL, 0x11, 0xA2, 0, 0, 5, 8 }, { "ALT", "Alt", NULL, 0x12, 0xA4, 0, 8, 5, 8 },
	{ "SPACE", "Space", NULL, 0x20, 0, 0, 16, 5, 26 }, { "DELETE", "Del", "Delete", 0x2E, 0, 0, 42, 5, 6 },
	{ "LEFT", "<", "Left arrow", 0x25, 0, 0, 48, 5, 4 }, { "DOWN", "v", "Down arrow", 0x28, 0, 0, 52, 5, 4 },
	{ "RIGHT", ">", "Right arrow", 0x27, 0, 0, 56, 5, 4 },

	{ "INSERT", "Ins", "Insert", 0x2D, 0, 1, 0, 0, 4 }, { "HOME", "Home", NULL, 0x24, 0, 1, 4, 0, 4 },
	{ "END", "End", NULL, 0x23, 0, 1, 8, 0, 4 },
	{ "SCROLLLOCK", "ScrLk", "Scroll Lock", 0x91, 0, 1, 0, 1, 4 }, { "PAUSE", "Pause", NULL, 0x13, 0, 1, 4, 1, 4 },
	{ "PRINT", "PrtSc", "Print Screen", 0x2C, 0, 1, 8, 1, 4 },
	{ "NUMLOCK", "Num", "Num Lock", 0x90, 0, 1, 16, 0, 4 }, { "NUMDIVIDE", "/", "Numpad /", 0x6F, 0, 1, 20, 0, 4 },
	{ "NUMMULTIPLY", "*", "Numpad *", 0x6A, 0, 1, 24, 0, 4 }, { "NUMMINUS", "-", "Numpad -", 0x6D, 0, 1, 28, 0, 4 },
	{ "NUM7", "7", "Numpad 7", 0x67, 0, 1, 16, 1, 4 }, { "NUM8", "8", "Numpad 8", 0x68, 0, 1, 20, 1, 4 },
	{ "NUM9", "9", "Numpad 9", 0x69, 0, 1, 24, 1, 4 }, { "NUMPLUS", "+", "Numpad +", 0x6B, 0, 1, 28, 1, 4 },
	{ "NUM4", "4", "Numpad 4", 0x64, 0, 1, 16, 2, 4 }, { "NUM5", "5", "Numpad 5", 0x65, 0, 1, 20, 2, 4 },
	{ "NUM6", "6", "Numpad 6", 0x66, 0, 1, 24, 2, 4 },
	{ "NUM1", "1", "Numpad 1", 0x61, 0, 1, 16, 3, 4 }, { "NUM2", "2", "Numpad 2", 0x62, 0, 1, 20, 3, 4 },
	{ "NUM3", "3", "Numpad 3", 0x63, 0, 1, 24, 3, 4 },
	{ "NUM0", "0", "Numpad 0", 0x60, 0, 1, 16, 4, 8 }, { "NUMPERIOD", ".", "Numpad .", 0x6E, 0, 1, 24, 4, 4 },
};
#define KEY_COUNT ((int)(sizeof(control_keys) / sizeof(control_keys[0])))
const int control_key_count = KEY_COUNT;

#ifdef HOST_RGSS
/* What RGSS3's own Input module reads from the keyboard (RPG Maker's default keys). */
static const struct { u8 vk, key; } rgss_keyboard[] =
{
	{ 0x28, RGSS_DOWN }, { 0x62, RGSS_DOWN }, { 0x25, RGSS_LEFT }, { 0x64, RGSS_LEFT },
	{ 0x27, RGSS_RIGHT }, { 0x66, RGSS_RIGHT }, { 0x26, RGSS_UP }, { 0x68, RGSS_UP },
	{ 0x20, RGSS_C }, { 0x0D, RGSS_C }, { 'Z', RGSS_C }, { 0x1B, RGSS_B }, { 0x60, RGSS_B }, { 'X', RGSS_B },
	{ 0x10, RGSS_A }, { 'A', RGSS_X }, { 'S', RGSS_Y }, { 'D', RGSS_Z },
	{ 0x21, RGSS_L }, { 'Q', RGSS_L }, { 0x22, RGSS_R }, { 'W', RGSS_R },
	{ 0x10, RGSS_SHIFT }, { 0x11, RGSS_CTRL }, { 0x12, RGSS_ALT },
	{ 0x74, RGSS_F5 }, { 0x75, RGSS_F6 }, { 0x76, RGSS_F7 }, { 0x77, RGSS_F8 }, { 0x78, RGSS_F9 },
};

/* ...and from a gamepad. */
static const struct { u8 input, key; } rgss_gamepad[] =
{
	{ XB_DDOWN, RGSS_DOWN }, { XB_DLEFT, RGSS_LEFT }, { XB_DRIGHT, RGSS_RIGHT }, { XB_DUP, RGSS_UP },
	{ XB_LDOWN, RGSS_DOWN }, { XB_LLEFT, RGSS_LEFT }, { XB_LRIGHT, RGSS_RIGHT }, { XB_LUP, RGSS_UP },
	{ XB_A, RGSS_C }, { XB_B, RGSS_B }, { XB_X, RGSS_A }, { XB_Y, RGSS_X },
	{ XB_LB, RGSS_L }, { XB_RB, RGSS_R }, { XB_BACK, RGSS_Y }, { XB_START, RGSS_Z },
};
#endif

/* ---------------------------------------------------------------- defaults */

static const struct { const char* id; u32 set; } default_keys[] =
{
	{ "Z", BIT(BTN_A) }, { "ENTER", BIT(BTN_A) }, { "X", BIT(BTN_B) }, { "ESC", BIT(BTN_B) | BIT(BTN_START) },
	{ "SHIFT", BIT(BTN_Y) }, { "A", BIT(BTN_X) }, { "S", BIT(BTN_ZL) }, { "D", BIT(BTN_ZR) },
	{ "PAGEUP", BIT(BTN_L) }, { "PAGEDOWN", BIT(BTN_R) }, { "CTRL", BIT(BTN_SELECT) },
	{ "UP", BIT(BTN_DUP) | BIT(BTN_CUP) }, { "DOWN", BIT(BTN_DDOWN) | BIT(BTN_CDOWN) },
	{ "LEFT", BIT(BTN_DLEFT) | BIT(BTN_CLEFT) }, { "RIGHT", BIT(BTN_DRIGHT) | BIT(BTN_CRIGHT) },
};

/* By letter, not by place: "press A" on screen means the 3DS's A. The Circle Pad is the D-pad too,
 * because VX Ace games walk with the D-pad and many ignore the left stick. */
static const u32 default_xbox[XB_COUNT] =
{
	[XB_A] = BIT(BTN_A), [XB_B] = BIT(BTN_B), [XB_X] = BIT(BTN_X), [XB_Y] = BIT(BTN_Y),
	[XB_LB] = BIT(BTN_L), [XB_RB] = BIT(BTN_R), [XB_LT] = BIT(BTN_ZL), [XB_RT] = BIT(BTN_ZR),
	[XB_BACK] = BIT(BTN_SELECT), [XB_START] = BIT(BTN_START),
	[XB_DUP] = BIT(BTN_DUP) | BIT(BTN_CUP), [XB_DDOWN] = BIT(BTN_DDOWN) | BIT(BTN_CDOWN),
	[XB_DLEFT] = BIT(BTN_DLEFT) | BIT(BTN_CLEFT), [XB_DRIGHT] = BIT(BTN_DRIGHT) | BIT(BTN_CRIGHT),
	[XB_RUP] = BIT(BTN_SUP), [XB_RDOWN] = BIT(BTN_SDOWN), [XB_RLEFT] = BIT(BTN_SLEFT), [XB_RRIGHT] = BIT(BTN_SRIGHT),
};

/* ---------------------------------------------------------------- state */

static ControlMode mode = CTL_KEYBOARD;
static u32 key_map[KEY_COUNT], xbox_map[XB_COUNT];
static char ini_path[64];

static u32 last_held = ~0u, ignored;
static u8 vk_state[256];
static u32 rgss_keys;
static u8 pad_state[12];       /* XINPUT_GAMEPAD */
static u32 pad_packet = 1;     /* 0 would read as "never connected" to some scripts */

static u32* map_of(ControlMode m) { return m == CTL_XBOX ? xbox_map : key_map; }
int controls_target_count(ControlMode m) { return m == CTL_XBOX ? XB_COUNT : KEY_COUNT; }
static const char* target_id(ControlMode m, int t) { return m == CTL_XBOX ? xbox[t].id : control_keys[t].id; }

const char* controls_target_name(ControlMode m, int t)
{
	if (m == CTL_XBOX) return xbox[t].name;
	return control_keys[t].name ? control_keys[t].name : control_keys[t].label;
}

ControlMode controls_mode(void) { return mode; }
void controls_set_mode(ControlMode m) { mode = m; last_held = ~0u; }
u32 controls_get(ControlMode m, int t) { return map_of(m)[t]; }
void controls_set(ControlMode m, int t, u32 set) { map_of(m)[t] = set; last_held = ~0u; }

void controls_reset(ControlMode m)
{
	last_held = ~0u;
	if (m == CTL_XBOX) { memcpy(xbox_map, default_xbox, sizeof(xbox_map)); return; }
	memset(key_map, 0, sizeof(key_map));
	for (size_t i = 0; i < sizeof(default_keys) / sizeof(default_keys[0]); i++)
		for (int k = 0; k < KEY_COUNT; k++)
			if (strcmp(control_keys[k].id, default_keys[i].id) == 0) key_map[k] = default_keys[i].set;
}

const char* button_name(int b) { return buttons[b].name; }
const char* button_short_name(int b) { return buttons[b].brief; }

/* ---------------------------------------------------------------- .ini file
 *
 *   mode=keyboard
 *   screen=fit
 *   zoom=0
 *   [keyboard]
 *   Z=A
 *   UP=DUP+CIRCLEUP
 *   [xbox]
 *   A=A
 *
 * A section in the file replaces that whole map: keys it doesn't list have no button. */

static const char* const mode_ids[CTL_MODE_COUNT] = { "keyboard", "xbox" };
static const char* const screen_ids[SCREEN_SIZE_COUNT] = { "fit", "wider", "stretch" };
static ScreenSize screen_size = SCREEN_FIT;

static int map_zoom;

int controls_map_zoom(void) { return map_zoom; }
void controls_set_map_zoom(int zoom) { map_zoom = zoom < 0 ? 0 : zoom > ZOOM_MAX ? ZOOM_MAX : zoom; }

ScreenSize controls_screen_size(void) { return screen_size; }
void controls_set_screen_size(ScreenSize size) { if (size < SCREEN_SIZE_COUNT) screen_size = size; }

static u32 parse_set(char* s)
{
	u32 set = 0;
	for (char* tok = strtok(s, "+ "); tok; tok = strtok(NULL, "+ "))
		for (int b = 0; b < BTN_COUNT; b++)
			if (strcasecmp(tok, buttons[b].id) == 0) set |= BIT(b);
	return set;
}

static bool load(void)
{
	FILE* f = fopen(ini_path, "r");
	if (!f) return false;
	char line[256];
	int section = -1;
	while (fgets(line, sizeof(line), f))
	{
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[')
		{
			section = -1;
			for (int m = 0; m < CTL_MODE_COUNT; m++)
			{
				size_t n = strlen(mode_ids[m]);
				if (strncasecmp(line + 1, mode_ids[m], n) != 0 || line[1 + n] != ']') continue;
				section = m;
				memset(map_of(m), 0, controls_target_count(m) * sizeof(u32));
			}
			continue;
		}
		char* eq = strchr(line, '=');
		if (!eq) continue;
		*eq = 0;
		if (section < 0)
		{
			for (int m = 0; m < CTL_MODE_COUNT; m++)
				if (strcasecmp(line, "mode") == 0 && strcasecmp(eq + 1, mode_ids[m]) == 0) mode = m;
			for (int z = 0; z < SCREEN_SIZE_COUNT; z++)
				if (strcasecmp(line, "screen") == 0 && strcasecmp(eq + 1, screen_ids[z]) == 0) screen_size = z;
			if (strcasecmp(line, "zoom") == 0) controls_set_map_zoom(atoi(eq + 1));
			continue;
		}
		for (int t = 0; t < controls_target_count(section); t++)
			if (strcasecmp(line, target_id(section, t)) == 0) map_of(section)[t] = parse_set(eq + 1);
	}
	fclose(f);
	return true;
}

bool controls_save(void)
{
	savepath_make_dirs(CONTROLS_DIR);
	FILE* f = fopen(ini_path, "w");
	if (!f) { log_printf("Couldn't save the controls to %s\n", ini_path); return false; }
	fprintf(f, "mode=%s\n", mode_ids[mode]);
	fprintf(f, "screen=%s\n", screen_ids[screen_size]);
	if (HOST_ZOOM) fprintf(f, "zoom=%d\n", map_zoom);
	for (int m = 0; m < CTL_MODE_COUNT; m++)
	{
		fprintf(f, "\n[%s]\n", mode_ids[m]);
		for (int t = 0; t < controls_target_count(m); t++)
		{
			u32 set = map_of(m)[t];
			if (!set) continue;
			fprintf(f, "%s=", target_id(m, t));
			const char* sep = "";
			for (int b = 0; b < BTN_COUNT; b++)
				if (set & BIT(b)) { fprintf(f, "%s%s", sep, buttons[b].id); sep = "+"; }
			fputc('\n', f);
		}
	}
	bool ok = !ferror(f);
	if (fclose(f) != 0) ok = false;
	log_printf(ok ? "Controls saved: %s\n" : "Couldn't save the controls to %s\n", ini_path);
	return ok;
}

static void autoinput_load(void);

void controls_init(void)
{
	u64 tid = 0;
	APT_GetProgramID(&tid);
	snprintf(ini_path, sizeof(ini_path), CONTROLS_DIR "/%016llX.ini", tid);
	for (int m = 0; m < CTL_MODE_COUNT; m++) controls_reset(m);
	bool saved = load();
	autoinput_load();
	log_printf("Controls: %s, %s; screen: %s, map zoom: %d%%\n", mode == CTL_XBOX ? "Xbox controller" : "keyboard", saved ? ini_path : "default buttons",
	           screen_ids[screen_size], map_zoom);
}

/* ---------------------------------------------------------------- test input */

/* A test hook for emulator runs, where a hidden window gets no keys: if autoinput.txt exists in HOST_DIR,
 * each line "<seconds> <button> [<seconds held>]" holds that button (an id from the buttons table:
 * A, START, DUP, ...) at that time since boot, for 0.2 s unless given, and "<seconds> TOUCH <x> <y>" taps the
 * bottom screen there. Each counts for at least one frame, however slow. Ten seconds after the last one the log says
 * "Test input: done", for scripts to stop at. Without the file nothing happens. */
#define AUTOINPUT_PATH HOST_DIR "/autoinput.txt"
#define AUTOINPUT_MAX 256
static struct { u64 from, to; u32 key; s16 x, y; bool used; } autoinput[AUTOINPUT_MAX];
static int autoinput_count;

static void autoinput_load(void)
{
	FILE* f = fopen(AUTOINPUT_PATH, "r");
	if (!f) return;
	u64 now = osGetTime();
	char line[128], id[32];
	while (autoinput_count < AUTOINPUT_MAX && fgets(line, sizeof(line), f))
	{
		double at, hold = 0.2, y = 0;
		int n = sscanf(line, "%lf %31s %lf %lf", &at, id, &hold, &y);
		if (n < 2) continue;
		if (n == 4 && strcasecmp(id, "TOUCH") == 0)
		{
			autoinput[autoinput_count].from = now + (u64)(at * 1000);
			autoinput[autoinput_count].to = now + (u64)(at * 1000) + 200;
			autoinput[autoinput_count].x = (s16)hold;
			autoinput[autoinput_count].y = (s16)y;
			autoinput[autoinput_count++].key = KEY_TOUCH;
			continue;
		}
		for (int b = 0; b < BTN_COUNT; b++)
			if (strcasecmp(id, buttons[b].id) == 0)
			{
				autoinput[autoinput_count].from = now + (u64)(at * 1000);
				autoinput[autoinput_count].to = now + (u64)((at + hold) * 1000);
				autoinput[autoinput_count++].key = buttons[b].key;
				break;
			}
	}
	fclose(f);
	log_printf("Test input: %d presses from %s\n", autoinput_count, AUTOINPUT_PATH);
}

static bool autoinput_on(int i, u64 now)
{
	if (now < autoinput[i].from || (now >= autoinput[i].to && autoinput[i].used)) return false;
	autoinput[i].used = true;
	return true;
}

static u32 keys_held(void)
{
	u32 h = host_keys();
	u64 now = autoinput_count ? osGetTime() : 0;
	for (int i = 0; i < autoinput_count; i++)
		if (autoinput[i].key != KEY_TOUCH && autoinput_on(i, now)) h |= autoinput[i].key;
	static bool done;
	if (autoinput_count && !done)
	{
		done = true;
		for (int i = 0; i < autoinput_count && done; i++) done = autoinput[i].used && now > autoinput[i].to + 10000;
		if (done) log_printf("Test input: done\n");
	}
	return h;
}

bool controls_touch(int* x, int* y)
{
	u64 now = autoinput_count ? osGetTime() : 0;
	for (int i = 0; i < autoinput_count; i++)
		if (autoinput[i].key == KEY_TOUCH && autoinput_on(i, now)) { *x = autoinput[i].x; *y = autoinput[i].y; return true; }
	return host_touch(x, y);
}

/* ---------------------------------------------------------------- each frame */

u32 buttons_held(void)
{
	u32 h = keys_held(), set = 0;
	for (int b = 0; b < BTN_COUNT; b++) if (h & buttons[b].key) set |= BIT(b);
	return set;
}

void controls_ignore_held(void) { ignored = buttons_held(); last_held = ~0u; }

/* How far a set of buttons is pushed, 0 to 1: sticks give their real position. */
static float strength(u32 set, u32 held, const float stick[8])
{
	float best = 0;
	for (int b = 0; b < BTN_COUNT; b++)
	{
		if (!(set & BIT(b))) continue;
		float v = b >= BTN_CUP ? stick[b - BTN_CUP] : (held & BIT(b)) ? 1.0f : 0.0f;
		if ((ignored & BIT(b)) != 0) v = 0;
		if (v > best) best = v;
	}
	return best;
}

static s16 axis(int minus, int plus, u32 held, const float stick[8])
{
	float v = strength(xbox_map[plus], held, stick) - strength(xbox_map[minus], held, stick);
	return (s16)(v * 32767.0f);
}

/* Stick positions for up, down, left, right of the Circle Pad then the C-Stick. In sixteenths, so a
 * stick at rest doesn't count as a new controller state every frame. */
static void read_sticks(float out[8])
{
	circlePosition c = { 0, 0 }, s = { 0, 0 };
	hidCircleRead(&c);
	irrstCstickRead(&s);
	const s16 v[8] = { c.dy, -c.dy, -c.dx, c.dx, s.dy, -s.dy, -s.dx, s.dx };
	for (int i = 0; i < 8; i++)
	{
		int step = v[i] < 24 ? 0 : v[i] * 16 / 148;
		out[i] = (step > 16 ? 16 : step) / 16.0f;
	}
}

static void update_xbox(u32 held)
{
	float stick[8];
	read_sticks(stick);
	u16 bits = 0;
	for (int t = 0; t < XB_COUNT; t++) if (xbox_map[t] & held) bits |= xbox[t].bit;
	s16 ax[4] = {
		axis(XB_LLEFT, XB_LRIGHT, held, stick), axis(XB_LDOWN, XB_LUP, held, stick),
		axis(XB_RLEFT, XB_RRIGHT, held, stick), axis(XB_RDOWN, XB_RUP, held, stick),
	};
	u8 now[12];
	memcpy(now, &bits, 2);
	now[2] = (u8)(strength(xbox_map[XB_LT], held, stick) * 255);
	now[3] = (u8)(strength(xbox_map[XB_RT], held, stick) * 255);
	memcpy(now + 4, ax, 8);
	if (memcmp(now, pad_state, sizeof(now)) == 0) return;
	memcpy(pad_state, now, sizeof(now));
	if (++pad_packet == 0) pad_packet = 1;
}

void controls_update(void)
{
	u32 held = buttons_held();
	ignored &= held;
	held &= ~ignored;
	if (mode == CTL_XBOX) update_xbox(held);
	if (held == last_held) return;
	last_held = held;

	memset(vk_state, 0, sizeof(vk_state));
	rgss_keys = 0;
	if (mode == CTL_XBOX)
	{
#ifdef HOST_RGSS
		for (size_t i = 0; i < sizeof(rgss_gamepad) / sizeof(rgss_gamepad[0]); i++)
			if (xbox_map[rgss_gamepad[i].input] & held) rgss_keys |= BIT(rgss_gamepad[i].key);
#endif
		return;
	}
	for (int k = 0; k < KEY_COUNT; k++)
	{
		if (!(key_map[k] & held)) continue;
		vk_state[control_keys[k].vk] = 0x80;
		if (control_keys[k].vk2) vk_state[control_keys[k].vk2] = 0x80;
	}
#ifdef HOST_RGSS
	for (size_t i = 0; i < sizeof(rgss_keyboard) / sizeof(rgss_keyboard[0]); i++)
		if (vk_state[rgss_keyboard[i].vk]) rgss_keys |= BIT(rgss_keyboard[i].key);
#endif
}

const u8* controls_vk_state(void) { return vk_state; }
u32 controls_rgss_keys(void) { return rgss_keys; }

bool controls_xinput_state(u8 out[16])
{
	if (mode != CTL_XBOX) return false;
	memcpy(out, &pad_packet, 4);
	memcpy(out + 4, pad_state, 12);
	return true;
}
