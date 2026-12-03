# Editing localization

The files in `mw2coop\localizedstrings` are the only source of translated wording. Edit them directly; no C table or text-generation script is involved.

- `mw2coop.str` contains mod UI, HUD and script strings, plus overrides for stock game references.
- `console.str` contains the developer-console wording.
- Any additional `*.str` file in this folder is loaded automatically at game startup.

A text is declared with the engine's usual format:

```text
REFERENCE           MW2COOP_MY_LABEL
LANG_ENGLISH        "My label"
LANG_RUSSIAN        "Моя надпись"
```

`REFERENCE` is the exact name used by the game's script, menu or C code. The loader accepts any name; it does not need to be registered in a C array first. A `REFERENCE` can also be the name of a stock game string, in which case the supplied language replaces that language's original text.

Russian corrections imported from external remaster datasets are checked against the original game's `REFERENCE` list before being added. Only keys that exist in the vanilla game are eligible; entries with unchanged wording are unnecessary, and entries whose formatting arguments (`&&1`, key hints or printf placeholders) do not match the vanilla call site must be reviewed rather than copied blindly. Stock overrides should normally provide only `LANG_RUSSIAN`, leaving every other game language untouched.

## Language fallback

For a stock game reference, an omitted language keeps the game's original wording. For a `MW2COOP_*` reference, if only one language is supplied, that text is used for the other language as a fallback. Console strings also fall back to the available translation.

When the same `REFERENCE` appears in more than one `.str` file, files are loaded in alphabetical order (case-insensitive). A later file replaces only the language fields it explicitly supplies.

## Formatting

- Save files as UTF-8. The game-facing text is converted to Windows-1251 when loaded.
- Write a line break as `\n`; escape a quote as `\"` and a literal backslash as `\\`.
- Keep game key hints such as `[{+activate}]` unchanged.
- Console strings may contain `%s` / `%d`; keep their order and types exactly as expected by the calling code. Unsafe format translations are rejected by the console's format check.
- `LANG_RUSSIAN #same` reuses the English value.

Restart the game after editing the files. The log reports how many references were loaded from each `.str` file.

## Literal text replacements

Use a replacement rule when a small wording or punctuation correction occurs inside many stock strings. This avoids copying whole subtitle or UI entries just to change one repeated fragment. Put the rule outside any `REFERENCE` block:

```text
REPLACE_RUSSIAN "Мактавиш" "МакТавиш"
REPLACE_RUSSIAN "МакТавиш :" "МакТавиш:"
REPLACE_ENGLISH "old fragment" "new fragment"

// For text drawn by the game even when there is no LocalizeEntry / Russian translation:
REPLACE_RUSSIAN_DRAW "MUSEUM" "МУЗЕЙ"
REPLACE_ENGLISH_DRAW "OLD LABEL" "New label"
```

- `REPLACE_RUSSIAN` / `REPLACE_ENGLISH` apply to resolved localization entries and `.str` text, as before.
- `REPLACE_RUSSIAN_DRAW` / `REPLACE_ENGLISH_DRAW` run before text is queued for rendering. On the supported MW2 SP x64 build, the loader scans executable PE sections for direct relative `CALL` / tail-`JMP` references to `R_AddCmdDrawText` and routes matching call sites through the replacement layer. This is intended to cover hard-coded `itemDef` expressions such as `exp text ( "MUSEUM" )`, which have no `REFERENCE` or Russian equivalent. The existing late render-command hook remains a fallback for paths that bypass the API and still converts pad-button markers. These rules affect visible rendered text only; they do not change the underlying menu/script data, console GDI text, or text baked into images.
- The x64 API hook is guarded by the known executable PE timestamp and image size; on other or moved builds, or for indirect calls that do not contain a direct relative reference, only the late render-command fallback is available and may not see every UI path. The log reports the number of direct callers found/hooked and logs the first use of each matched draw rule. Check for both `R_AddCmdDrawText entry xrefs: ...` and `draw rule first used: ...` when verifying a hard-coded label. Draw-time rules can also affect localized text. Use the `_DRAW` form for hard-coded or untranslated labels; do not duplicate the same correction in both scopes unless that is intentional.
- Draw-time replacement results are stored in immutable process-lifetime strings because the renderer may retain their pointers after queuing the command. The late hook recognizes already-replaced text and does not run ordered rules twice.
- All rules are literal, case-sensitive, and replace every occurrence. Rules run in deterministic file-loading order and then line order; later rules can match earlier results.
- The source fragment must not be empty. The replacement may be empty to remove a fragment. Quotes, backslashes and `\n` use the same escaping as ordinary `.str` values.
- Keep formatting arguments and key hints (such as `&&1`, `%s`, and `[{+activate}]`) intact unless changing them is specifically intended; replacement rules are literal and do not validate call-site formatting.
