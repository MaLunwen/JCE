# editor/resources/ — Editor-Shipped Assets

## Identity
- **Role**: assets bundled INTO the editor binary (icon, fonts, i18n strings).
- **Mount**: PhysFS mount point `/editor` (editor process only).

## File map
- `JCE_icon.png`            — editor window icon.
- Shared defaults in `engine/ui/fonts/` supply stock Latin and CJK fallbacks.
  Installed fonts and explicit overrides retain priority.
- `assets/i18n/<locale>.json` holds complete editor catalogs. `en.json` provides the source keys.
- `assets/i18n/preview/<locale>.json` holds partial catalogs. Missing entries fall back at lookup. Keep the source text for Arabic in logical Unicode order.
- `assets/locale-fonts/` contains editor-only fallback faces and their redistribution notices.

## Rules
1. **Editor-only** — never mounted by the game runtime.
2. **Fonts must include CJK ranges** (zh/ja/ko) — baseline ImGui Latin is not enough.
3. Use flat JSON key/value pairs and UTF-8 with LF. Keep printf arguments, template placeholders and literal command-line options intact.
4. Use a stable locale code as the filename and set `_meta.nativeName` to the native language name. The editor discovers locales from its PAK and saves the code in preferences.
5. **License**: every font's license note goes into `THIRD_PARTY_LICENSES.md`.

## Common tasks
- **Edit translations** → modify `assets/i18n/<lang>.json` → run `python tools/sort_i18n.py` → commit.
- Add new UI strings to English and all complete catalogs. Run `python tools/sort_i18n.py --check --strict` and `python tools/lint/i18n_audit.py`. Move a preview to the complete catalog directory after reviewing its translations, checking key parity, and testing menus, text layout and input in the editor.

Cadence help follows the shared editor preferences. Active and Play preview default
to 60 FPS. Idle, pause and background add no cap until the user selects one.
Positive project and editor bounds compose by the minimum. Keep all locales
synchronized with the cadence owner.

Build Profiles help in every locale distinguishes SDK-native CMake/Ninja builds
from engine-workspace scripts/Conan, build-cache executable from Pack destination,
and default Dist single-executable publication from explicit Release development
packages that may contain companion files.


Profiler interval/cadence labels in every locale distinguish the current UI
wall interval from the status bar's rolling UI update rate. Neither represents
presentation FPS. Keep the current interval, history summary, clipboard rate
and explanatory tooltip keys synchronized; do not relabel backend/GPU waits as
current UI subphases.

Trace toolbar labels distinguish automatic cursor refresh from producer
recording. All locales provide explicit recording-on/off text and explain
retained history when recording is off; refresh never enables recording.
