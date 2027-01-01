"""Put c/prelude.js into a C header, so it travels inside the program. Run after editing it."""

import pathlib

C = pathlib.Path(__file__).resolve().parent.parent / "c"


def main():
    data = (C / "prelude.js").read_text(encoding="utf-8").replace("\r\n", "\n").encode()
    rows = [", ".join(f"0x{b:02x}" for b in data[i : i + 16]) for i in range(0, len(data), 16)]
    text = "/* Made by tools/embed_prelude.py from prelude.js. Do not edit. */\n"
    text += "static const char BV_PRELUDE[] = {\n    " + ",\n    ".join(rows) + ",\n    0x00\n};\n"
    (C / "bv_prelude.h").write_text(text, encoding="ascii", newline="\n")
    print(f"c/bv_prelude.h: {len(data)} bytes of JavaScript")


if __name__ == "__main__":
    main()
