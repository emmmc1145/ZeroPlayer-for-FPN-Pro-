// 生成卡上用位图字库（LVGL bin，bpp4，26px，显式符号表）
const fs = require("fs");
const MOD = "C:/Users/sunyu/AppData/Local/npm-cache/_npx/5e891675aaf2bdf7/node_modules/lv_font_conv";
const convert = require(MOD + "/lib/convert");

const FONT = "C:/Windows/Fonts/simhei.ttf";   // 黑体，与卡上那份 simhei_gb2312_26_full.bin 同源
const syms = fs.readFileSync("build_symbols.txt", "utf8");

convert({
  size: 26,
  bpp: 4,                        // 黑体笔画细，4bit 抗锯齿比 2bit 干净
  no_compress: true,             // 压缩字体在 LVGL 9 里逐字形解压，实测慢 100 倍
  no_kerning: true,
  format: "bin",
  output: "ui26.bin",
  font: [{ source_path: FONT, source_bin: fs.readFileSync(FONT), ranges: [{ symbols: syms }] }],
}).then((files) => {
  const k = Object.keys(files)[0];
  fs.writeFileSync("fonts/ui26.bin", files[k]);
  console.log("生成 fonts/ui26.bin：" + files[k].length + " 字节");
}).catch((e) => { console.error("ERR " + e.message); process.exit(1); });
