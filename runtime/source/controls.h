#pragma once
#include <3ds.h>
#include <stdbool.h>

/*
 * Button mapping: what each 3DS button looks like to the game.
 *
 * The game is shown either a keyboard (VX Ace: GetKeyboardState, GetAsyncKeyState and RGSS3's own Input;
 * MV: keydown and keyup events) or an Xbox controller (VX Ace: XInput, and RGSS3's Input with its usual
 * gamepad layout; MV: navigator.getGamepads). Each has its own map,
 * from a target (a key or a controller input) to the set of 3DS buttons that hold it down, so one
 * button can do two things and two buttons can do the same thing.
 *
 * The maps are edited on the bottom screen (ctlpanel.c) and kept per game in
 * sdmc:/rpgcia/controls/<title id>.ini.
 */

typedef enum { CTL_KEYBOARD, CTL_XBOX, CTL_MODE_COUNT } ControlMode;

/* The 3DS's buttons, in the order of button_names. A set of them is a u32 of (1 << button). */
typedef enum
{
	BTN_A, BTN_B, BTN_X, BTN_Y, BTN_L, BTN_R, BTN_ZL, BTN_ZR, BTN_START, BTN_SELECT,
	BTN_DUP, BTN_DDOWN, BTN_DLEFT, BTN_DRIGHT,
	BTN_CUP, BTN_CDOWN, BTN_CLEFT, BTN_CRIGHT,   /* Circle Pad */
	BTN_SUP, BTN_SDOWN, BTN_SLEFT, BTN_SRIGHT,   /* C-Stick */
	BTN_COUNT
} Button;

/* Xbox controller inputs. The stick directions are separate targets. */
typedef enum
{
	XB_A, XB_B, XB_X, XB_Y, XB_LB, XB_RB, XB_LT, XB_RT, XB_BACK, XB_START, XB_LS, XB_RS,
	XB_DUP, XB_DDOWN, XB_DLEFT, XB_DRIGHT,
	XB_LUP, XB_LDOWN, XB_LLEFT, XB_LRIGHT,
	XB_RUP, XB_RDOWN, XB_RLEFT, XB_RRIGHT,
	XB_COUNT
} XboxInput;

/* A keyboard key. */
typedef struct
{
	const char* id;      /* name in the .ini file */
	const char* label;   /* text on the key */
	const char* name;    /* full name; NULL = same as the label */
	u8 vk, vk2;          /* Windows virtual-key codes it holds down (vk2 = 0: just one) */
	u8 page;             /* 0 = main keys, 1 = numpad and navigation */
	s16 x, y, w;         /* place on its page: quarter key widths, row, width in quarters */
} KeyDef;

extern const KeyDef control_keys[];
extern const int control_key_count;

/* Call once at start-up: defaults, then this game's saved map. */
void controls_init(void);
bool controls_save(void);

ControlMode controls_mode(void);
void controls_set_mode(ControlMode mode);

/* How the game's picture fills the 400x240 top screen. Kept in the same file as the buttons. */
typedef enum
{
	SCREEN_FIT,       /* keeps its shape: black bars where it doesn't fill the screen */
	SCREEN_WIDER,     /* half way between fit and stretch: thinner bars, a little stretched */
	SCREEN_STRETCH,   /* fills the whole screen */
	SCREEN_SIZE_COUNT
} ScreenSize;

/* How much bigger the map is drawn than the rest (engines with HOST_ZOOM), in percent of the way from not at
 * all to ZOOM_MAX, where one pixel of the game is one of the screen's. */
#define ZOOM_MAX 100
int controls_map_zoom(void);
void controls_set_map_zoom(int zoom);

ScreenSize controls_screen_size(void);
void controls_set_screen_size(ScreenSize size);

/* Targets of a mode (keys or Xbox inputs) and the buttons mapped to them. */
int controls_target_count(ControlMode mode);
const char* controls_target_name(ControlMode mode, int target);
u32 controls_get(ControlMode mode, int target);
void controls_set(ControlMode mode, int target, u32 buttons);
void controls_reset(ControlMode mode);

const char* button_name(int button);         /* "Circle Pad up" */
const char* button_short_name(int button);   /* "ZL"; directions are drawn as arrows instead */
/* Buttons held right now, as a set. Directions count past half way. */
u32 buttons_held(void);
/* Whether the bottom screen is touched, and where. */
bool controls_touch(int* x, int* y);

/* Reads the buttons and works out what the game sees. Call after hidScanInput. */
void controls_update(void);
/* Buttons that are held now don't count until they've been let go (after closing the panel). */
void controls_ignore_held(void);

/* 256 bytes, 0x80 for each virtual key that's down, as GetKeyboardState reports them. */
const u8* controls_vk_state(void);
/* RGSS3 Input keys that are down, as (1 << RgssKey). */
u32 controls_rgss_keys(void);

/* Fills in a 16-byte XINPUT_STATE. False if no Xbox controller is "plugged in". */
bool controls_xinput_state(u8 out[16]);
