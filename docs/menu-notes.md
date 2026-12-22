# Menu: working notes

For whoever continues the work on the menu, human or AI. The subject is the menu of the original firmware and nothing
else: other feature branches of this fork play no part in it, are not merged into it and are not mentioned in it.
One exception, on the owner's request: `rssi-history-graph` (signal graph on the RSSI screen) is merged into this branch.

## Design rules (from the owner)

- **Nothing hidden.** A function that no screen shows is pointless: it needs a tile, a row or a key hint. No secret key
  combination as the only way to something.
- **The menu has the geometry of the keypad**, 3 rows and 4 columns. A tile is where its key is:

      [GREEN] [up] [down] [RED]     soft keys, only to operate the screen, never menu entries
         1      2     3     *
         4      5     6     0
         7      8     9     #

  Labels of the soft keys are at the bottom edge of the screen, above the keys.
- **Settings pages are tiles too**, with name and value: number key or arrows select, the knob changes the value.
  A setting with two values switches at once with its key; others are only selected. Related settings share a tile
  (marked `+`): the knob sets the first of them on the tile itself, the same number again or `GREEN` (*OPEN*) shows the others
  on a second page. After the knob `GREEN` is *OK* and saves. A tile only opens at once when the knob cannot set the value it
  shows (Name, Freq, Location). The line at the bottom has the setting with its whole value. Entries that do not apply (FM / DMR) are not shown.
- **Colours tell something, never decorate.** Settings pages: the number of a tile is green, its name light grey, the value
  bold white or in its colour. The selection is grey, the main menu and its groups keep green.
  Values: green = good, default; orange = warning; red = faulty. Rx is green, Tx is red. "On" is green and "Off" is red in all
  submenus; only an "On" that stops or risks something (TX inhibit, PTT latch, VOX, locked channels) is orange.
  Other settings get a colour only when their state matters; plain values are white, n/a is grey.
- **All submenus use this grid**, also the pages behind a tile and the quick menus (asked for twice). Rows are only for lists
  whose length depends on the codeplug or the user: zones, contacts, Waypoints, Sked, and the colours of a theme.
  A text to type (name, number) is a line alone on the screen.
- **Every list with up to 10 entries** shows row numbers, and the number key opens the row. Longer lists have no numbers.
- **Stored quickkeys keep working.** Do not change existing values of `enum MENU_SCREENS` (IDs up to 31 are stored),
  of `quickkeyAction_t`, or the entry positions in the option lists and `CH_DETAILS_*`. New values go at the end.
- **RAM and flash are scarce.** Measure both after each change.

## How it is built

- `tileColour()` of a page: the colour of each value (`TILE_GOOD`, `TILE_WARNING`, `TILE_FAULT`, `TILE_RX`, `TILE_TX`).
- `mainMenuItems[]` and `group...Items[]` in `menuSystem.c`: the entries of each menu.
- `menuTiles.c` / `.h`: geometry, soft keys, and the engine of the settings pages. The order of the entries is
  1 .. 9, 0, *, #. A page keeps its own code for each entry and has a table `pageTilesTable[]` (Channel details: `tilesFM[]`,
  `tilesDMR[]`). A new entry must get a place in the table; a `_Static_assert` on the number of entries reminds of it.
- `rowNames[]` of a page: the short names on the second pages, by entry. `noKnob`: entries the knob does not set. `picks`: entries whose key does what `GREEN` does.
- `tileNames[]` in `menuDisplayMenuList.c`: short names of menu entries, 6 characters. The full name is below the tiles.
- `menuTiles.c`, the tables, and the pages Channel details, Contact details, Quickkeys and Themes are after the codec
  (`.upper_text`), where about 100 kB of flash are free. See the linker script: a file has to be in all four lists there.
- `listDigitsMode()` in `menuSystem.c`: the lists that take the digits. *Open* acts like `GREEN`; *select* only moves the
  cursor, where `GREEN` saves, changes or transmits (DTMF quick list, Waypoints, Sked). A list that
  draws its own rows also calls `menuListEnableDigits()`. Left out: screens where digits type a value, and Calibration.
- Quickkeys of the decoders: `quickkeyActionForDecoder()` and `decViewString[]` (`menuDecoders.c`).
- Icons: edit `docs/icons/icons.txt`, run `docs/icons/make_icons.py`.

## Memory (arm-none-eabi-gcc 13.2, MDUV380)

| | upstream main | this branch |
|---|---|---|
| Main RAM free | 6120 | 4648 |
| Flash free below the codec (`0x807537C`) | 16564 | 27012 |

## Working with the owner

- Short messages, often new ones while the work is running: they are additions, not a restart.
- "Can you think about ..." asks for a proposal with a picture, not for code.
- "Feel free" / "yes, all" is a go-ahead: decide the details and say what was decided.
- He builds, flashes and pushes himself. Deliver a git bundle with the commands to apply it, one topic per commit.
- Say whether a picture of a screen is drawn from the code or taken on the radio, and what was not tested on the radio.

## Assumptions, not confirmed by the owner

- Signal as a quick menu, and RSSI on `0` of the main menu, were chosen by the AI.
- The grouping of the settings pages, and which settings get a warning colour, are the AI's.
- The short names and the icons of Waypoints and Sked are the AI's choice.
- He has no GPS. Nothing here has been tried on the radio yet; the menus were run in an ARM emulator (Unicorn) key by key.

## Open

- Zone and contact lists have no soft key labels yet (they use the whole screen for rows).
- Contact details: changing the type drops a number that was typed but not saved yet (upstream does this too).
- Upstream does not build for `MD2017` and `MD380` (before these changes too), so only `MDUV380` and `RT84_DM1701` were built.
