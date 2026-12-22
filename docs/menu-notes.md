# Menu: working notes

For whoever continues the work on the menu, human or AI. The subject is the menu of the original firmware and nothing
else: other feature branches of this fork play no part in it, are not merged into it and are not mentioned in it.

## Design rules (from the owner)

- **Nothing hidden.** A function that no screen shows is pointless: it needs a tile, a row or a key hint. No secret key
  combination as the only way to something.
- **3 x 3 like the keypad.** Groups with up to 9 entries on the keys `1`-`9`; every tile has its number, an icon and a name.
- **Every list with up to 9 entries** shows row numbers, and the number key opens the row. Longer lists have no numbers.
- **Stored quickkeys keep working.** Do not change existing values of `enum MENU_SCREENS` (IDs up to 31 are stored),
  of `quickkeyAction_t`, or the entry positions in the option lists and `CH_DETAILS_*`. New values go at the end.
- **RAM and flash are scarce.** Measure both after each change.

## How it is built

- `mainMenuItems[]` and `group...Items[]` in `menuSystem.c`: the entries of each menu.
- `tileNames[]` in `menuDisplayMenuList.c`: short names, for names that do not fit. 8 characters in 3 columns, 6 in
  4 columns (Options has 10 entries). The bottom bar shows the full name.
- `listDigitsMode()` in `menuSystem.c`: the lists that take the digits. *Open* acts like `GREEN`; *select* only moves the
  cursor, where `GREEN` saves, changes or transmits (channel quick menu, DTMF quick list, Waypoints, Sked). A list that
  draws its own rows also calls `menuListEnableDigits()`. Left out: screens where digits type a value, and Calibration.
- Quickkeys of the decoders: `quickkeyActionForDecoder()` and `decViewString[]` (`menuDecoders.c`).
- Icons: edit `docs/icons/icons.txt`, run `docs/icons/make_icons.py`.

## Memory (arm-none-eabi-gcc 13.2, MDUV380)

| | upstream main | this branch |
|---|---|---|
| Main RAM free | 6120 | 6008 |
| Flash free below the codec (`0x807537C`) | 16564 | 14484 |

## Working with the owner

- Short messages, often new ones while the work is running: they are additions, not a restart.
- "Can you think about ..." asks for a proposal with a picture, not for code.
- "Feel free" / "yes, all" is a go-ahead: decide the details and say what was decided.
- He builds, flashes and pushes himself. Deliver a git bundle with the commands to apply it, one topic per commit.
- Say whether a picture of a screen is drawn from the code or taken on the radio, and what was not tested on the radio.

## Assumptions, not confirmed by the owner

- Signal as a quick menu for RSSI and Last heard follows from "nothing hidden"; he did not pick it himself.
- The short names and the icons of Waypoints and Sked are the AI's choice.
- He has no GPS. Waypoints was checked by reading the code only. Nothing here has been tried on the radio yet.

## Open

- **Channel details**: 29 rows in one list, many of them `n/a` depending on FM / DMR. Proposal: 3 x 3 tiles that show the
  values, each opening a short list; only the keys 4 and 5 differ between FM and DMR. Not built, waits for his answer.
