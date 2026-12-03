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
