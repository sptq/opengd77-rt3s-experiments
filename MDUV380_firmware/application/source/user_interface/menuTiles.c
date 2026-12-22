/*
 * Fork: Decoders screen (main menu > Decoders), by Marcin SP7TQ. The tone decoders that run on
 * the FM RX audio next to the APRS decoder (functions/aprsRx.c, toneRxDecoders.c), one view each,
 * cycled with '#':
 *   DTMF  decoded digits (large font), sequences also go to the event log
 *   CW    decoded text, speed and tone
 *   STQC  Digitex / Platan selcalls (receive only): address / command and the tones as sent
 * '0' clears the current view. The capture runs while this screen is open (as on APRS RX) and,
 * with APRS RX in the background, all the time.
 *
 * Use of this source code or binary releases for commercial purposes is
 * strictly forbidden (see license.txt).
 */

// Fork: menus as tiles in the geometry of the keypad, see menuTiles.h
#include <string.h>
#include "user_interface/uiGlobals.h"
#include "user_interface/uiUtilities.h"
#include "user_interface/uiLocalisation.h"
#include "user_interface/menuTiles.h"
#include "functions/sound.h"

#if defined(HAS_MENU_TILES)

#define TILE_CHARS        6
#define ROWS_ABOVE       (-MENU_START_ITERATION_VALUE)  // rows of a list above the middle: it starts under the title

static const menuTiles_t *layout = NULL; // NULL: the current menu has no tiles
static bool listView;                    // the entries of the tile that holds currentItemIndex
static bool selecting;
static bool ownTitle;
static uint16_t valueHash;               // text of the selected entry: did a key change it?
static char selectedText[SCREEN_LINE_BUFFER_SIZE + 4];
static bool selectedHasValue;            // the knob changes it

// Tile 0 .. 11: key, and its place on the screen (row * 4 + column)
static const char tileKeys[] = "1234567890*#";
static const uint8_t tileCells[MENU_TILES_MAX] = { 0, 1, 2, 4, 5, 6, 8, 9, 10, 7, 3, 11 };

void menuTilesPosition(int tile, int16_t *x, int16_t *y)
{
	*x = (int16_t)(2 + ((tileCells[tile] % 4) * (TILE_W + 1)));
	*y = (int16_t)(MENU_HEADER_HEIGHT + 2 + ((tileCells[tile] / 4) * (TILE_H + 1)));
}

char menuTilesKey(int tile)
{
	return tileKeys[tile];
}

int menuTilesFromKey(char key)
{
	const char *p = ((key != 0) ? strchr(tileKeys, key) : NULL);

	return ((p != NULL) ? (int)(p - tileKeys) : -1);
}

int menuTilesStep(int tile, int numTiles, int step)
{
	int cell = tileCells[tile];

	for (int n = 0; n < MENU_TILES_MAX; n++)
	{
		cell = ((cell + MENU_TILES_MAX + step) % MENU_TILES_MAX);
		for (int t = 0; t < numTiles; t++)
		{
			if (tileCells[t] == cell)
			{
				return t;
			}
		}
	}
	return tile;
}

static void softKeyLabel(int column, const char *text, themeItem_t colour)
{
	int16_t x = (int16_t)(2 + (column * (TILE_W + 1)));

	displayThemeApply(colour, THEME_ITEM_BG_MENU_NAME);
	displayFillRect(x, TILE_SOFTKEYS_Y, TILE_W, 1, false); // the colour of the key
	displayPrintCore((x + ((TILE_W - ((int16_t)strlen(text) * 6)) / 2)), (TILE_SOFTKEYS_Y + 3), text, FONT_SIZE_1, TEXT_ALIGN_LEFT, false);
}

void menuTilesSoftKeys(const char *green, bool arrows, const char *red)
{
	displayThemeApply(THEME_ITEM_BG_MENU_NAME, THEME_ITEM_BG);
	displayFillRect(0, TILE_SOFTKEYS_Y, DISPLAY_SIZE_X, (DISPLAY_SIZE_Y - TILE_SOFTKEYS_Y), false);
	softKeyLabel(0, green, THEME_ITEM_FG_RSSI_BAR);
	softKeyLabel(3, red, THEME_ITEM_FG_TX_COUNTER);
	if (arrows)
	{
		int16_t y = (TILE_SOFTKEYS_Y + 3);
		int16_t up = (2 + (TILE_W + 1) + (TILE_W / 2));
		int16_t down = (up + TILE_W + 1);

		displayThemeApply(THEME_ITEM_FG_MENU_NAME, THEME_ITEM_BG_MENU_NAME);
		displayFillTriangle(up, y, (up - 5), (y + 5), (up + 5), (y + 5), true);
		displayFillTriangle(down, (y + 5), (down - 5), y, (down + 5), y, true);
	}
	displayThemeResetToDefault();
}

void menuTilesInfo(const char *text)
{
	displayThemeApply(THEME_ITEM_FG_MENU_NAME, THEME_ITEM_BG);
	displayPrintCore(4, TILE_INFO_Y, text, FONT_SIZE_3, TEXT_ALIGN_LEFT, false);
	displayThemeResetToDefault();
}

static bool isItem(uint32_t mask, int item)
{
	return ((item >= 0) && (item < 32) && ((mask & MENU_TILE_BIT(item)) != 0));
}

static bool applies(int item)
{
	return ((layout->applies == NULL) || layout->applies(item));
}

static int tileOf(int item)
{
	for (int t = 0; t < layout->numTiles; t++)
	{
		for (int i = 0; (i < MENU_TILE_ITEMS_MAX) && (layout->tiles[t].items[i] != MENU_TILE_END); i++)
		{
			if (layout->tiles[t].items[i] == item)
			{
				return t;
			}
		}
	}
	return 0;
}

static int getRows(int tile, uint8_t *rows)
{
	int n = 0;

	for (int i = 0; (i < MENU_TILE_ITEMS_MAX) && (n < MENU_TILE_ROWS_MAX) && (layout->tiles[tile].items[i] != MENU_TILE_END); i++)
	{
		if (applies(layout->tiles[tile].items[i]))
		{
			rows[n++] = layout->tiles[tile].items[i];
		}
	}
	return n;
}

// The entry a tile stands for: the first one that applies (or the first one, n/a)
static int firstItem(int tile)
{
	uint8_t rows[MENU_TILE_ROWS_MAX];

	return ((getRows(tile, rows) > 0) ? rows[0] : layout->tiles[tile].items[0]);
}

// One entry: set on the tile itself. A typed one needs its own screen
static bool isSingle(int tile)
{
	return ((layout->tiles[tile].items[1] == MENU_TILE_END) && (isItem(layout->typed, layout->tiles[tile].items[0]) == false));
}

// A quickkey is being set or carried out: the page shows the selected entry alone
static bool isQuickkeyView(void)
{
	return ((menuDataGlobal.menuOptionsSetQuickkey != 0) || (menuDataGlobal.menuOptionsTimeout > 0));
}

void menuTilesOpen(const menuTiles_t *newLayout)
{
	layout = newLayout;
	listView = false;
	selecting = false;
}

void menuTilesSetLayout(const menuTiles_t *newLayout)
{
	layout = newLayout;
}

void menuTilesClose(void)
{
	ownTitle = false;
	layout = NULL;
}

bool menuTilesOwnTitle(void)
{
	bool own = ownTitle;

	ownTitle = false;
	return own;
}

bool menuTilesInList(void)
{
	return listView;
}

void menuTilesSetList(bool list)
{
	listView = list;
}

bool menuTilesSelectingItem(void)
{
	return selecting;
}

const char *menuTilesTitle(const char *pageTitle)
{
	int tile = tileOf(menuDataGlobal.currentItemIndex);

	ownTitle = true;
	if (listView)
	{
		return layout->tiles[tile].name;
	}
	if (isQuickkeyView() == false)
	{
		menuDataGlobal.currentItemIndex = firstItem(tile);
	}
	return pageTitle;
}

int menuTilesItem(int loopOffset)
{
	if (isQuickkeyView())
	{
		return ((loopOffset == 0) ? menuDataGlobal.currentItemIndex : MENU_OFFSET_BEFORE_FIRST_ENTRY);
	}

	if (listView == false)
	{
		int tile = (loopOffset - MENU_START_ITERATION_VALUE);

		return ((tile < layout->numTiles) ? firstItem(tile) : MENU_OFFSET_AFTER_LAST_ENTRY);
	}

	uint8_t rows[MENU_TILE_ROWS_MAX];
	int n = getRows(tileOf(menuDataGlobal.currentItemIndex), rows);
	int r = (loopOffset + ((n > 1) ? ROWS_ABOVE : 0)); // a single row in the middle (its cursor is there)

	if (r < 0)
	{
		return MENU_OFFSET_BEFORE_FIRST_ENTRY;
	}
	return ((r < n) ? rows[r] : MENU_OFFSET_AFTER_LAST_ENTRY);
}

bool menuTilesDrawEntry(int loopOffset, int item, const char *entryText, int32_t optStart)
{
	char value[SCREEN_LINE_BUFFER_SIZE + 1];

	if ((layout == NULL) || isQuickkeyView())
	{
		return false;
	}

	if (item == menuDataGlobal.currentItemIndex)
	{
		valueHash = 0;
		for (const char *p = entryText; *p; p++)
		{
			valueHash = (uint16_t)((valueHash * 31U) + (uint8_t)*p);
		}
		snprintf(selectedText, sizeof(selectedText), "%s", entryText);
		selectedHasValue = ((optStart > 0) || isItem(layout->toggles, item));
	}

	if (listView)
	{
		uint8_t rows[MENU_TILE_ROWS_MAX];

		if (getRows(tileOf(item), rows) > 1)
		{
			menuListSetRowNumber(loopOffset + ROWS_ABOVE + 1);
		}
		return false;
	}

	int k = (loopOffset - MENU_START_ITERATION_VALUE);
	const menuTile_t *tile = &layout->tiles[k];
	int16_t x, y;
	bool selected = (item == menuDataGlobal.currentItemIndex);
	char num[2] = { menuTilesKey(k), 0 };

	menuTilesPosition(k, &x, &y);

	value[0] = 0;
	if ((layout->value == NULL) || (layout->value(k, value, sizeof(value)) == false))
	{
		const char *p = (entryText + ((optStart > 0) ? optStart : 0));

		while (*p == ' ')
		{
			p++;
		}
		if ((optStart <= 0) && (strlen(p) > TILE_CHARS)) // an entry without a value, only its name
		{
			p = "...";
		}
		snprintf(value, sizeof(value), "%s", p);
	}
	value[TILE_CHARS] = 0;

	displayThemeApply((selected ? THEME_ITEM_BG_MENU_ITEM_SELECTED : THEME_ITEM_BG_HEADER_TEXT), THEME_ITEM_BG);
	displayFillRect(x, y, TILE_W, TILE_H, false);
	displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
	displayPrintCore((x + 2), (y + 1), num, FONT_SIZE_1, TEXT_ALIGN_LEFT, selected);
	displayPrintCore((x + ((TILE_W - ((int16_t)strlen(tile->name) * 6)) / 2)), (y + 9), tile->name, FONT_SIZE_1, TEXT_ALIGN_LEFT, selected);
	displayThemeApply(THEME_ITEM_FG_MENU_ITEM, THEME_ITEM_BG);
	displayPrintCore((x + ((TILE_W - ((int16_t)strlen(value) * 6)) / 2)), (y + 18), value, FONT_SIZE_1_BOLD, TEXT_ALIGN_LEFT, selected);
	displayThemeResetToDefault();
	return true;
}

void menuTilesFinish(void)
{
	int item = menuDataGlobal.currentItemIndex;
	int tile = tileOf(item);
	const char *green;
	const char *hint;

	if (isQuickkeyView())
	{
		return;
	}

	green = ((layout->greenKey != NULL) ? layout->greenKey(item) : NULL);
	if (((listView == false) && (isSingle(tile) == false)) || isItem(layout->actions, item))
	{
		green = "OPEN";
	}
	menuTilesSoftKeys(((green != NULL) ? green : "OK"), ((listView == false) || (layout->tiles[tile].items[1] != MENU_TILE_END)), "BACK");

	if (listView == false)
	{
		menuTilesInfo((layout->tiles[tile].text[0] != 0) ? layout->tiles[tile].text : selectedText);
		if (isSingle(tile) && selectedHasValue && (isItem(layout->actions, item) == false))
		{
			displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
			displayPrintCore((DISPLAY_SIZE_X - 14), (TILE_INFO_Y + 5), "<>", FONT_SIZE_1_BOLD, TEXT_ALIGN_LEFT, false); // the knob
			displayThemeResetToDefault();
		}
		return;
	}

	hint = ((layout->hint != NULL) ? layout->hint(item) : NULL);
	if (hint == NULL)
	{
		hint = (isItem(layout->typed, item) ? "#: type the value" : (isItem(layout->actions, item) ? "" : "Knob: change the value"));
	}
	displayThemeApply(THEME_ITEM_FG_DECORATION, THEME_ITEM_BG);
	displayPrintCore(4, (TILE_SOFTKEYS_Y - 11), hint, FONT_SIZE_1, TEXT_ALIGN_LEFT, false);
	displayThemeResetToDefault();
}

static void redraw(uiEvent_t *ev, void (*pageHandler)(uiEvent_t *ev))
{
	uiEvent_t r = *ev;

	r.keys.key = 0;
	r.keys.event = 0;
	r.buttons = 0;
	r.events = FUNCTION_EVENT;
	r.function = FUNC_REDRAW;
	selecting = true;
	menuDataGlobal.newOptionSelected = true;
	pageHandler(&r);
	selecting = false;
}

// The other one of two values: RIGHT, or LEFT when RIGHT changed nothing
static void switchValue(uiEvent_t *ev, void (*pageHandler)(uiEvent_t *ev))
{
	uiEvent_t k = *ev;
	int menuNum = menuSystemGetCurrentMenuNumber();
	uint16_t before;

	redraw(ev, pageHandler);
	before = valueHash;

	k.keys.event = (KEY_MOD_UP | KEY_MOD_PRESS); // the pages take RIGHT / LEFT on the press or on the release
	k.keys.key = KEY_RIGHT;
	pageHandler(&k);
	if ((valueHash == before) && (menuSystemGetCurrentMenuNumber() == menuNum) && isItem(layout->toggles, menuDataGlobal.currentItemIndex))
	{
		k.keys.key = KEY_LEFT;
		pageHandler(&k);
	}
}

static void openTile(uiEvent_t *ev, int tile, void (*pageHandler)(uiEvent_t *ev))
{
	uint8_t rows[MENU_TILE_ROWS_MAX];

	menuDataGlobal.currentItemIndex = firstItem(tile);
	if (getRows(tile, rows) > 0)
	{
		listView = true;
	}
	else
	{
		nextKeyBeepMelody = (int16_t *)MELODY_ERROR_BEEP; // all n/a
	}
	redraw(ev, pageHandler);
}

static void step(uiEvent_t *ev, int n, void (*pageHandler)(uiEvent_t *ev))
{
	int tile = tileOf(menuDataGlobal.currentItemIndex);

	if (listView == false)
	{
		menuDataGlobal.currentItemIndex = firstItem(menuTilesStep(tile, layout->numTiles, n));
	}
	else
	{
		uint8_t rows[MENU_TILE_ROWS_MAX];
		int count = getRows(tile, rows);

		for (int i = 0; i < count; i++)
		{
			if (rows[i] == menuDataGlobal.currentItemIndex)
			{
				menuDataGlobal.currentItemIndex = rows[(i + count + n) % count];
				break;
			}
		}
	}
	redraw(ev, pageHandler);
}

static void digit(uiEvent_t *ev, int n, void (*pageHandler)(uiEvent_t *ev))
{
	if (listView == false)
	{
		if ((n < 0) || (n >= layout->numTiles))
		{
			return;
		}
		if (isSingle(n) == false)
		{
			openTile(ev, n, pageHandler);
			return;
		}
		menuDataGlobal.currentItemIndex = firstItem(n);
	}
	else
	{
		uint8_t rows[MENU_TILE_ROWS_MAX];

		if ((n < 0) || (n >= getRows(tileOf(menuDataGlobal.currentItemIndex), rows)))
		{
			return;
		}
		menuDataGlobal.currentItemIndex = rows[n];
	}

	if (isItem((layout->toggles | layout->actions), menuDataGlobal.currentItemIndex))
	{
		switchValue(ev, pageHandler);
	}
	else
	{
		redraw(ev, pageHandler);
	}
}

void menuTilesHandleEvent(uiEvent_t *ev, void (*pageHandler)(uiEvent_t *ev))
{
	int tile = tileOf(menuDataGlobal.currentItemIndex);
	bool sk2 = (BUTTONCHECK_DOWN(ev, BUTTON_SK2) != 0);

	if (ev->events & FUNCTION_EVENT)
	{
		// A quickkey on an entry opens its tile. Entry 0 without a function is also what the main menu
		// stores for the page as a whole
		if ((QUICKKEY_TYPE(ev->function) == QUICKKEY_MENU) && (ev->function != FUNC_REDRAW) && (QUICKKEY_FUNCTIONID(ev->function) == 0))
		{
			int item = QUICKKEY_ENTRYID(ev->function);
			int t = tileOf(item);

			listView = ((item != 0) && (firstItem(t) != MENU_TILE_END) && (isSingle(t) == false) && applies(item));
		}
		pageHandler(ev);
		return;
	}

	if (((ev->events & KEY_EVENT) == 0) || isQuickkeyView())
	{
		pageHandler(ev);
		return;
	}
	menuDataGlobal.menuOptionsTimeout = 0; // -1: a quickkey has just been set

	bool isDigit = ((ev->keys.key >= KEY_0) && (ev->keys.key <= KEY_9));
	int keyTile = menuTilesFromKey(ev->keys.key);

	// '*' and '#' are tiles too, but not rows of a list: they have other uses there
	if (isDigit || ((listView == false) && (keyTile >= 0) && (keyTile < layout->numTiles)))
	{
		if (EVENTCHECK_SHORTUP(ev->keys) == false)
		{
			return;
		}
		if ((sk2 == false) || (isDigit == false))
		{
			digit(ev, keyTile, pageHandler);
		}
		else if ((listView == false) && (isSingle(tile) == false))
		{
			saveQuickkeyMenuIndex(ev->keys.key, menuSystemGetCurrentMenuNumber(), menuDataGlobal.currentItemIndex, 0); // opens the tile
			menuDataGlobal.menuOptionsTimeout = 0;
		}
		else
		{
			pageHandler(ev);
		}
		return;
	}

	if (KEYCHECK_PRESS(ev->keys, KEY_DOWN))
	{
		step(ev, 1, pageHandler);
		return;
	}
	if (KEYCHECK_PRESS(ev->keys, KEY_UP))
	{
		step(ev, -1, pageHandler);
		return;
	}

	if (listView)
	{
		if (KEYCHECK_SHORTUP(ev->keys, KEY_RED))
		{
			listView = false;
			redraw(ev, pageHandler);
			return;
		}
	}
	else if (isSingle(tile) == false)
	{
		if (KEYCHECK_SHORTUP(ev->keys, KEY_GREEN) && (sk2 == false))
		{
			openTile(ev, tile, pageHandler);
			return;
		}
		if ((ev->keys.key == KEY_LEFT) || (ev->keys.key == KEY_RIGHT))
		{
			return; // no value on this tile
		}
	}

	pageHandler(ev);
}

#endif
