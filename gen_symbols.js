// 生成字库字符表：GB2312 全字集 + ASCII/Latin + 常用标点符号（补齐 list 里显示成方块的 "-" "·" "—" 等）
const fs = require("fs");

// 1) GB2312：一级 + 二级汉字（0xB0A1–0xF7FE，跳过未定义码位）
const dec = new TextDecoder("gbk");
let han = "";
for (let hi = 0xB0; hi <= 0xF7; hi++) {
  for (let lo = 0xA1; lo <= 0xFE; lo++) {
    const s = dec.decode(new Uint8Array([hi, lo]));
    if (s && s.length === 1 && s !== "\uFFFD") han += s;
  }
}

// 2) 逐区间罗列（lv_font_conv 的 range 展开对 bin 写入器不可靠，一律显式列举）
function span(a, b) { let s = ""; for (let c = a; c <= b; c++) s += String.fromCodePoint(c); return s; }

const ascii   = span(0x20, 0x7E);          // ASCII 可见字符（含 '-'）
const latin1  = span(0xA0, 0xFF);          // Latin-1 补充
const genPunc = span(0x2000, 0x206F);      // 常用标点：– — ‘ ’ “ ” … ‰ † ‡ • ‥ ※
const cjkSym  = span(0x3000, 0x303F);      // 、。〈〉《》「」『』【】〔〕〖〗
const fullFrm = span(0xFF01, 0xFF5E);      // 全角 ASCII（含 －）
const arrows  = span(0x2190, 0x2199);      // ← ↑ → ↓ ↔ ↕ ↖ ↗ ↘ ↙
const cjkEnc  = span(0x3200, 0x32FF);      // ㈠ ㈡ ㊀ 等带括号/圈的字
const circled = span(0x2460, 0x24FF);      // ① ② ③ ⑴ ⑵ ⒈ ⒉
const misc    = "°±×÷·‰′″℃℉№Ω‰§¶©®™√∑∞≈≠≤≥±−√∛∫µ€£¥¢★☆♪♫♬♩☀☁☂☎☑✔✘✕✚✛✜✝✞✟↵⇒⇔∀∂∈∉∏−⋅⋯";
let out = ascii + latin1 + genPunc + cjkSym + fullFrm + arrows + cjkEnc + circled + misc + han;
out = Array.from(new Set(Array.from(out))).join("");

fs.writeFileSync("build_symbols.txt", out);
console.log("字符总数 " + Array.from(out).length);
