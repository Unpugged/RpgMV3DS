/* An ASCII pug for the top screen while a game loads (see bootpug.h). */
#include <3ds.h>
#include <string.h>

#include "bootpug.h"

static const char* const pug[] = {
	"",
	"",
	"               ++++++::++++++",
	"       #### +++::::::::::::::+++ ####",
	"   #######++:::::::~~~~~~:::::::++#######",
	"   #######::::::~~::::::::~~::::::#######",
	"   ######::::::::::~~~~~~::::::::::######",
	"   #####:::::::::~~::::::~~:::::::::#####",
	"   ####:::::::::::::~~~~:::::::::::::####",
	"    ###::::.@@@.::::::::::::.@@@.::::###",
	"    ##::::.@OO@@.::::::::::.@OO@@.::::##",
	"    #+::::@@OO@@.::::::::::.@OO@@@::::+#",
	"     +::::@@@@@@.::::::::::.@@@@@@::::+",
	"     ++:::.@@@@@.%%%@@@@%%%.@@@@@.:::++",
	"      +::::.@@@.%%%@.@@.@%%%.@@@.::::+",
	"      ++:::~:.%%%%%%@@@@%%%%%%.:~:::++",
	"       +::~~::%%%%%%%%%%%%%%%%::~~::+",
	"       +::~~:%%%%%%%%%%%%%%%%%%:~~::+",
	"        +:~~::% %%%%%  %%%%% %::~~:+",
	"        ++:~::%% %%% %% %%% %%::~:++",
	"         ++~~::%%% %%%%%% %%%::~~++",
	"          ++~~:::%%%UUUU%%%:::~~++",
	"            ++::::::UUUU::::::++",
	"              +++:::UUUU:::+++",
	"                  +++UU+++",
};
#define ROWS (int)(sizeof(pug) / sizeof(pug[0]))
#define COLS 44

static u32 colour(char c)
{
	switch (c)
	{
	case '#': return 0x5C402C;   /* ears */
	case '%': return 0x785842;   /* muzzle */
	case '@': return 0x645048;   /* eyes, nose */
	case '.': return 0x5A4638;
	case 'O': return 0xFFFFFF;
	case 'U': return 0xFF788C;   /* tongue */
	case '~': return 0x966C44;   /* wrinkles */
	case '+': return 0xC8A06C;
	default:  return 0xE8C490;   /* fawn */
	}
}

/* Both buffers, in the BGR8 gfxInitDefault sets up, with the console's 8x8 font. Columns are stored bottom up. */
void bootpug_draw(void)
{
	const ConsoleFont* f = &consoleGetDefault()->font;
	for (int pass = 0; pass < 2; pass++)
	{
		u16 h, w;   /* 240, 400 */
		u8* fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &h, &w);
		memset(fb, 0, (size_t)w * h * 3);
		const int x0 = (w - COLS * 8) / 2, y0 = (h - ROWS * 8) / 2;
		for (int row = 0; row < ROWS; row++)
			for (int col = 0; pug[row][col]; col++)
			{
				const int ch = pug[row][col] - f->asciiOffset;
				if (pug[row][col] == ' ' || ch < 0 || ch >= f->numChars) continue;
				const u8* glyph = f->gfx + 8 * ch;
				const u32 rgb = colour(pug[row][col]);
				for (int y = 0; y < 8; y++)
					for (int x = 0; x < 8; x++)
						if (glyph[y] & (0x80 >> x))
						{
							u8* p = fb + ((size_t)(x0 + col * 8 + x) * h + (h - 1 - (y0 + row * 8 + y))) * 3;
							p[0] = (u8)rgb;
							p[1] = (u8)(rgb >> 8);
							p[2] = (u8)(rgb >> 16);
						}
			}
		gfxFlushBuffers();
		gfxSwapBuffers();
		gspWaitForVBlank();
	}
}
