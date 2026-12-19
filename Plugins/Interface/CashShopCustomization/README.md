# CashShopCustomization 1.0.0

Customize the native Cash Shop, its tabs and its two search forms. All nine switches default to off. Loading the plugin at defaults installs zero hooks. Requires RoPluginHost API 7.

## Installation for the verified 2026.12.18 build

1. Close the game and manager. Check the executable and host against the SHA-256 values below before using this DLL with the existing installation.
2. Copy **CashShopCustomization.dll** and **CashShopCustomization.toml** from `rodecomp-plugins/build/plugins/` into `rodecomp-plugins-2026.12.18/plugins-build/plugins/`. Leave the executable, host, other plugins and data files in place.
3. Open **RO Plugins.exe** with the existing client selected. Use the install page to install only **CashShopCustomization**, enable it, choose the settings and restart the client. The bundled manager can show the English fallback because translations are embedded when the manager is compiled.
4. To undo the changes, switch off this plugin in the manager and restart. Settings are read at startup.

| Verified file | SHA-256 |
| --- | --- |
| Ragexe.exe | `5C02A65DBEB999E8C633527BF27C733A45F82580E1450D7B7361B3B3DDC1CFBE` |
| RoPluginHost.dll | `9C5ACB6DDE5210AA7F84CDFCDB6006A5E592D07664A69D4DD881DD00A53D6A2E` |

A different executable or host needs a fresh compatibility check with the matching sources and build. Keep the native shop available. Leave CustomUI off or exclude both `cashShop` and `additional` from its Windows list. HideFeatures can suppress the shop. WebServices can handle links. No changes to ClientInfo or preview flags are needed. CashShop 1.2.2 retains its icon, points and cart logic. Keep both preview options off for a standard 8-byte catalog. CaseInsensitiveSearch 1.0.2 is optional. With its CashShop switch on, both searches use the same case-insensitive Windows comparison.

## Tabs

| Switch | Setting | Effect |
| --- | --- | --- |
| ManageTabs | TabOrder | Show 1–10 distinct IDs from left to right. The default is `[0, 1, 2, 3, 4, 5, 6, 7, 9]`. |
| UseNames | Names | Draw short labels on the original icons. The native game uses icons without captions. |
| UseTooltips | Tooltips | Replace individual hover texts. |
| UseImages | NormalImages, SelectedImages, DisabledImages | Use local BMP paths. Normal also covers hover. |

Each text or image list counts from **ID 0**, regardless of display order. Keep empty strings in unused positions. Missing entries retain the native resource. Original IDs are New (0), Popular (1), Limited Sale (2), Rental Equipment (3), Permanent Equipment (4), Scrolls (5), Consumables (6), Other (7), Special (8) and Account Limited (9). The first configured tab opens by default. An explicit visible server selection can change it.

Special uses the promotion list and skips inactive records marked 0xFFFF. Account Limited requires its own server support. Both may be empty. Search (10) only holds results. Changing tabs never changes the catalog, generates offers or assigns new protocol IDs.

Use short names that fit within 54 pixels (48 for ten tabs). Supply UTF-8 text representable in the active game code page. Use uncompressed 56 × 31, 24-bit, bottom-up BMPs with a 40-byte information header and pixel offset 54. Relative paths start in the client directory. Invalid orders, text or images produce a log entry and retain the native behavior for that setting.

### Example for an installed TOML

Use the manager or add each `value` to its **existing** settings table in the installed file. The following excerpt enables two tabs and names ID 6. The remaining text and image options are independent.

```toml
[settings.ManageTabs]
value = true

[settings.TabOrder]
value = [6, 0]

[settings.UseNames]
value = true

[settings.Names]
value = ["", "", "", "", "", "", "Items"]
```

## Search

- **GlobalClass** and **GlobalLevel** add fields to the original global search. With either enabled the search covers all categories, including hidden ones. It keeps the first regular match per item ID (0–7), then shows active promotions (8) and account-limited offers (9) on separate pages. The latter use six slots per page and retain the original stock and purchase checks. A catalog refresh discards the page snapshot. With both switches off the native global search keeps its original scope (0–7).
- **TabSearch** adds a second row below the shop, increasing its height from 540 to 565 pixels. **TabClass** and **TabLevel** control its fields when that row is on. Select a tab before using it. Click the tab again to restore its list.
- Click the magnifying glass in the desired row to search. Changed fields alone do not apply filters. A blank name, `Class (any)` or an empty Level omits that criterion. The other criteria must all match. Only digits are accepted for level. The minimum and any active maximum are inclusive. A name-only search does not require a database.
- The dropdown maps 159 Renewal job states to job family, branch and tier. Mounted and cosmetic variants share the underlying job. The suffix `(T)` distinguishes transcendent third jobs. The check covers static Jobs, Classes and level limits. Scripts, character state, temporary buffs and other equipment checks remain with the server.

### Local item requirements

For Class or Level, set **Database** to a local copy of the Renewal `db` directory. The default is `CashShopCustomization/db` under the client. Copy the following complete files unchanged and include any extra Renewal imports referenced by them.

```text
db/item_db.yml
db/re/item_db.yml
db/re/item_db_usable.yml
db/re/item_db_equip.yml
db/re/item_db_etc.yml
db/import/item_db.yml
```

Keep the directory structure, refresh the copies after database changes and restart the game. No server connection or catalog YAML is used by the reader. Include only data you have permission to use locally. No item database is bundled.

The reader handles the standard block layout of the checked rAthena files, including Header.Clear, Renewal mode and ordered imports rooted at `db/`. It skips scripts and generator imports. Jobs replaces the previous mask. Classes updates individual flags. Both apply All first. Omitted values in an override keep the earlier value. The checked build uses MAX_LEVEL 275. The reader has no general YAML engine for inline maps, anchors, alternate schemas or non-ASCII import names. A missing import, detected parse failure, unknown ID or ambiguous display alias cancels the filtered request with a notice and log entry. A stale but readable copy cannot be detected automatically.

## Verification

The 2026.12.18 source base is `e5ec79398e9b8d29102796e9e302320e2fd1ec68` with rodecomp `ca379855a347f6fb8291aeb144162c9c88d39b62`. Run from the repository root with the pinned MSVC x86, SDK and VC9 kits. Omit `--no-exe` when the matching objects are absent.

```powershell
python scripts/build.py --plugin CashShopCustomization --no-exe --strict
python scripts/plugin_texts.py --check
python Plugins/Interface/CashShopCustomization/tests/check.py <client-folder> <db-folder> <original-tab-bmp>
```

The local build and strict check passed, with no relsig warnings. The loader uses 28 delay imports and 33 recorded functions including five unique hook targets. The installed and locally linked exe and host have identical code sections and matching relevant symbols, addresses and layouts. Debug information, anonymous type names and unused compiler-generated export names differ. The full files have different hashes.

Tests on 2026-12-18 passed with 29,362 item records, 159 job choices, both search scopes, tier and level limits, combined criteria, duplicate IDs, empty results, imports, overrides, missing and invalid data, BMP validation, UTF-8, CP949 and CP1252. A standalone x86 process loaded the DLL with a simulated host and checked all 512 switch combinations with CaseInsensitiveSearch absent, present with CashShop off and present with CashShop on. It also checked duplicate tab rejection. These tests verify initialization and data handling. They do not run the game or execute the detours against live windows.

### Manual checks pending in game

1. Check `plugins/status.txt` for `CashShopCustomization 1.0.0 loaded` and `RoPluginHost.log` for no failed or refused hooks. With defaults, expect the no-active-customizations message, zero hooks and the original nine buttons.
2. Test single switches and the combined setup. Look for one `hooked` entry per applicable function. The host uses addresses in its log. The values below apply only to the verified executable.

| Function | Address | When requested |
| --- | --- | --- |
| UICashShopWnd::OnCreate | 009C4790 | Any effective customization |
| UICashShopWnd::SendMsg | 009C7690 | Valid tab management or search changes |
| UICashShopWnd::Paint | 009C6580 | Tab search or either global filter |
| UIBmpRadioBtn::Paint | 009B5670 | Custom image paths or ten tabs |
| UIEditCtrl::Synchronize | 009F32D0 | An active Level field |

3. Reorder, remove and re-add tabs. Try one and ten tabs, labels with accents, hover text, each BMP state, an invalid BMP and duplicate IDs. Check the cart, banner, pagination and dropdown hit areas at the intended resolution.
4. Try name only, each filter alone, combined filters, blank fields, mixed case, pasted non-digits, no matches and a missing database. Verify that typing or selecting a class does not refresh the results. Compare the same query in All and Tab with CaseInsensitiveSearch on and off.
5. Verify the original price, quantity, cart, purchase confirmation and any supported account or sale limits with CashShop enabled. If the server provides special offers, navigate from regular to special result pages and back, then refresh. A server offering one item can only exercise part of this matrix. Disable this plugin, restart and confirm original behavior.

### Source inventory

`Plugin.cpp` implements settings, hooks and controls. `TabResources.h` and `Input.h` handle graphics and encoding. `Filters.h`, `ItemDatabase.h` and `Search.h` implement requirements and catalog filtering. `plugin.toml` contains manager settings. The build generates `relsig.lock`. `tests/Filters.cpp`, `tests/Startup.cpp` and `tests/check.py` run the offline checks. Manager text snapshots and translations live in the repository's official language directory.
