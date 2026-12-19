const fs = require("fs");
const convert = require("lv_font_conv/lib/convert");
const FONT = process.argv[2];
if (!FONT) throw new Error("Usage: node gen_font_menu.js <font.ttf>");
(async () => {
  const syms = fs.readFileSync("build_symbols.txt", "utf8");
  const files = await convert({
    size: 30, bpp: 2, no_compress: true, format: "lvgl", output: "font_menu_30.c",
    font: [{ source_path: FONT, source_bin: fs.readFileSync(FONT), ranges: [{ symbols: syms }] }],
    no_kerning: true, lv_include: "lvgl.h", lv_font_name: "font_menu_30",
  });
  for (const [name, buf] of Object.entries(files)) { fs.writeFileSync("main/ui/" + name, buf); console.log("wrote", name, buf.length); }
})().catch(e => { console.error("ERR", e.message); process.exit(1); });
