const fs = require("fs");
const MOD = "C:/Users/sunyu/AppData/Local/npm-cache/_npx/5e891675aaf2bdf7/node_modules/lv_font_conv";
const convert = require(MOD + "/lib/convert");
const FONT = "C:/Users/sunyu/Documents/night-player-fake-pod-nano-master/managed_components/lvgl__lvgl/scripts/built_in_font/SourceHanSansSC-Normal.otf";
(async () => {
  const syms = fs.readFileSync("build_symbols.txt", "utf8");
  const files = await convert({
    size: 26, bpp: 2, no_compress: true, format: "lvgl", output: "font_lyrics_26.c",
    font: [{ source_path: FONT, source_bin: fs.readFileSync(FONT), ranges: [{ symbols: syms }] }],
    no_kerning: true, lv_include: "lvgl.h", lv_font_name: "font_lyrics_26",
  });
  for (const [name, buf] of Object.entries(files)) { fs.writeFileSync("main/ui/" + name, buf); console.log("wrote", name, buf.length); }
})().catch(e => { console.error("ERR", e.message); process.exit(1); });
