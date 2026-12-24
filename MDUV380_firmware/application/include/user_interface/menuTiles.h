/*
 * Fork: menus as tiles in the geometry of the keypad.
 *
 *   [GREEN] [up] [down] [RED]    soft keys, their labels are at the bottom edge of the screen
 *      1      2     3     *
 *      4      5     6     0
 *      7      8     9     #
 *
 * A tile is where its key is. Tile n of a menu: 1 .. 9, 0, *, # (so up to 9 leave the right column free).
 * The settings pages show up to 12 tiles, each with its name and value.
 * A tile with one entry is set on the page itself, a tile with more opens a second page of tiles.
 * The pages keep their own code for the entries: they ask menuTilesItem() which entry to draw next,
 * and get only the events that concern the selected entry (menuDataGlobal.currentItemIndex).
 */
#ifndef _OPENGD77_MENUTILES_H_
#define _OPENGD77_MENUTILES_H_

#include <stdint.h>
#include <stdbool.h>
#include "user_interface/menuSystem.h"
#include "user_interface/uiEmcom.h"
#include "hardware/HX8353E.h"

#if defined(HAS_EMCOM_UI)
#define HAS_MENU_TILES
#endif

#if defined(HAS_MENU_TILES)

#define MENU_TILES_MAX        12
#define MENU_TILE_ITEMS_MAX    6
#define MENU_TILE_ROWS_MAX     5   // rows of a list
#define MENU_TILE_END       0xFF
#define MENU_TILE_CONST     __attribute__((section(".upper_text"))) // the tables go after the codec, see the linker script

typedef struct
{
	char    name[7];                    // on the tile, 6 characters
	uint8_t items[MENU_TILE_ITEMS_MAX]; // MENU_TILE_END after the last one. The first is set on the tile itself, the others behind it
} menuTile_t;

typedef struct
{
	uint8_t item;
	char    name[7];                    // 6 characters
} menuTileRowName_t;

// What the knob changes on a page, besides nonVolatileSettings. The last one has the size 0
typedef struct
{
	void   *data;
	size_t  size;
} menuTileState_t;

typedef struct
{
	const menuTile_t *tiles;
	const menuTileState_t *state;       // NULL: only nonVolatileSettings
	uint8_t           numTiles;
	bool              noQuickkeys;      // SK2 + digit is not for this page
	const menuTileRowName_t *rowNames;  // names of the entries behind the tiles, the last one has an empty name
	uint32_t          toggles;          // bit n: entry n has two values, its number key switches it
	uint32_t          actions;          // bit n: entry n opens something, its number key does it
	uint32_t          typed;            // bit n: the value of entry n is typed. Alone on its tile: GREEN opens a line, the keys type.
	                                    // Else '#' starts it (done by the page)
	uint32_t          noKnob;           // bit n: the knob does not change the value of entry n. First on a tile: its key opens the tile
	uint32_t          picks;            // bit n: entry n is chosen, its number key does what GREEN does
	bool            (*applies)(int item);                          // NULL: all. false: n/a now, no row in a list
	bool            (*value)(int tile, char *buf, size_t size);    // NULL or false: the value of the first entry
	themeItem_t     (*colour)(int item, bool onTile);              // NULL: all TILE_NEUTRAL. onTile: for the value on the tile of the item
	// NULL or false: found by stepping through the values. A frequency has too many: where it is in its band (10 Hz)
	bool            (*range)(int item, uint32_t *value, uint32_t *low, uint32_t *high);
	const char     *(*greenKey)(int item);                         // NULL (also as the result): "OK"
	const char     *(*hint)(int item);                             // NULL (also as the result): the usual one, in the lists
} menuTiles_t;

// Colours of values. "On" is green and "Off" is red, always. Other settings have a colour only when their state matters.
// Numbers, frequencies and tones have none, n/a is grey
#define TILE_NEUTRAL    THEME_ITEM_COLOUR_NONE
#define TILE_GOOD       THEME_ITEM_FG_RSSI_BAR
#define TILE_WARNING    THEME_ITEM_FG_RSSI_BAR_S9P
#define TILE_FAULT      THEME_ITEM_FG_ERROR_NOTIFICATION

#define MENU_TILE_BIT(item)    (1UL << (item))
#define MENU_TILES_TABLE(table) .tiles = (table), .numTiles = (sizeof(table) / sizeof((table)[0]))

// Geometry of the keypad, for all tile menus
#define TILE_W            38
#define TILE_H            27
#define TILE_INFO_Y      100
#define TILE_SOFTKEYS_Y  117
void menuTilesPosition(int tile, int16_t *x, int16_t *y);
char menuTilesKey(int tile);                        // '1' .. '9', '0', '*', '#'
int  menuTilesFromKey(char key);                    // -1: none
int  menuTilesStep(int tile, int numTiles, int step); // UP / DOWN: in the order of the screen
void menuTilesSoftKeys(const char *green, bool arrows, const char *red); // labels, 6 characters

void menuTilesOpen(const menuTiles_t *layout);      // first run of the page: the tiles
void menuTilesSetLayout(const menuTiles_t *layout); // the same page with other tiles (FM / DMR)
const char *menuTilesTitle(const char *pageTitle);  // call it before the title is drawn
int  menuTilesItem(int loopOffset);                 // as menuGetMenuOffset(), from MENU_START_ITERATION_VALUE to MENU_TILES_LAST_ITERATION
#define MENU_TILES_LAST_ITERATION   (MENU_START_ITERATION_VALUE + MENU_TILES_MAX - 1)
void menuTilesClear(void);                          // displayClearBuf() and displayRender() of the pages: not while
void menuTilesRender(void);                         // the values are counted or drawn over the page
void menuTilesFinish(void);                         // bottom bar, before menuTilesRender()
void menuTilesCursorColours(void);                  // for a cursor in the selected row
void menuTilesInfo(const char *text);               // the line above the soft keys
bool menuTilesInList(void);
void menuTilesSetList(bool list);
bool menuTilesSelectingItem(void);                  // FUNC_REDRAW of the tiles: another entry has been selected
void menuTilesHandleEvent(uiEvent_t *ev, void (*pageHandler)(uiEvent_t *ev));

// called by menuDisplayEntry(): true when the entry has been drawn as a tile
bool menuTilesDrawEntry(int loopOffset, int item, const char *entryText, int32_t optStart);
// menuSystem.c
void menuTilesClose(void);     // another menu: no tiles
void menuTilesTick(uiEvent_t *ev);
bool menuTilesQuiet(void);     // no voice prompts now
const char *menuTilesPath(void); // title of the page, on the second page of a tile. NULL: not there
bool menuTilesOwnTitle(void);  // the title is that of a page with tiles: no "1/22"

// Help (menuHelp.c), on '#': a text for each position of the page
// A position of the page. key 0: a setting on the second page of the tile before it
typedef struct
{
	char        key;
	const char *name;
	int         item;     // entry of the page. Menus: menu number, for the locks and decoders the string number
	bool        selected;
} menuHelpItem_t;

// Position n, false: after the last one, or no tiles
bool menuTilesHelpItem(int n, menuHelpItem_t *help);       // settings
bool menuDisplayListHelpItem(int n, menuHelpItem_t *help); // menus

bool menuTilesUseHash(void); // a settings page where '#' is something else
void menuHelpOpen(void);
bool menuHelpHandlesEvent(uiEvent_t *ev); // true: the help is on the screen, the menu does not get the event

// In the code of the pages. Without tiles (other radios) they are what the pages did before
#define MENU_PAGE_OPEN(layout)        menuTilesOpen(layout)
// The list of the values is made by stepping through them. What acts at once (hardware) has to wait then
bool menuTilesCounting(void);
#define MENU_PAGE_EFFECT(call)        do { if (menuTilesCounting() == false) { call; } } while (0)
#define MENU_PAGE_TITLE(title)        menuTilesTitle(title)
#define MENU_PAGE_LAST_ITERATION      MENU_TILES_LAST_ITERATION
#define MENU_PAGE_ITEM(numItems, i)   menuTilesItem(i)
#define MENU_PAGE_FINISH()            menuTilesFinish()
#define MENU_PAGE_CLEAR()             menuTilesClear()
#define MENU_PAGE_RENDER()            menuTilesRender()
#define MENU_PAGE_IS_LIST()           menuTilesInList()          // the entry has its line, with a cursor
#define MENU_PAGE_IS_SELECTING()      menuTilesSelectingItem()
#define MENU_PAGE_CURSOR_COLOURS()    menuTilesCursorColours()
#define MENU_PAGE_EVENT(ev, handler)  menuTilesHandleEvent(ev, handler)
#else
#define MENU_PAGE_OPEN(layout)
#define MENU_PAGE_EFFECT(call)        call
#define MENU_PAGE_TITLE(title)        (title)
#define MENU_PAGE_LAST_ITERATION      MENU_END_ITERATION_VALUE
#define MENU_PAGE_ITEM(numItems, i)   menuGetMenuOffset(numItems, i)
#define MENU_PAGE_FINISH()
#define MENU_PAGE_CLEAR()             displayClearBuf()
#define MENU_PAGE_RENDER()            displayRender()
#define MENU_PAGE_IS_LIST()           true
#define MENU_PAGE_IS_SELECTING()      false
#define MENU_PAGE_CURSOR_COLOURS()    displayThemeApply(THEME_ITEM_BG, THEME_ITEM_BG_MENU_ITEM_SELECTED)
#define MENU_PAGE_EVENT(ev, handler)  handler(ev)
#endif
#endif
