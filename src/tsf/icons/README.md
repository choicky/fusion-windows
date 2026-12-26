# Taskbar indicator icons

`tools/icons/make-indicator-icons.py` writes every `.ico` here with frames at 16, 20, 24, 28, 32, 40 and 48 px. The files are committed. The build does not run the script.

- `brand`: black F on a white tile with a half-opacity black edge, drawn by the script.
- `shuangpin`, `pinyin`, `english`: white glyphs for a dark taskbar. Also the coverage source for High Contrast.
- `dark_*`: dark glyphs for a light taskbar.

The outlines of 双, 拼 and 英 come from Noto Sans CJK SC Medium, SIL Open Font License 1.1 (<https://github.com/notofonts/noto-cjk>). Source file: `NotoSansCJK-Medium.ttc` from the Debian package `fonts-noto-cjk-extra` 1:20230817+repack1-3, SHA-256 `197d5e1e019faca33a4d55931c7d68b8056f3b97cb862049f5cb8de9efdfb8ce`. The font is not shipped.
