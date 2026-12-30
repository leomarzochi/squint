// The WASM engine ships without zxing's charset tables (third_party/PATCHES.md S-2). Text it cannot
// convert arrives as 0xFF + blocks [eci u16 LE][len u16 LE][bytes]; decode them here with TextDecoder.
const CP437 = 'ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜ¢£¥₧ƒáíóúñÑªº¿⌐¬½¼¡«»░▒▓│┤╡╢╖╕╣║╗╝╜╛┐└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u00a0';
const LABEL: Record<number, string> = {
  1: 'iso-8859-1', 3: 'iso-8859-1', 4: 'iso-8859-2', 5: 'iso-8859-3', 6: 'iso-8859-4', 7: 'iso-8859-5', 8: 'iso-8859-6',
  9: 'iso-8859-7', 10: 'iso-8859-8', 11: 'iso-8859-9', 12: 'iso-8859-10', 13: 'windows-874', 15: 'iso-8859-13',
  16: 'iso-8859-14', 17: 'iso-8859-15', 18: 'iso-8859-16', 20: 'shift_jis', 21: 'windows-1250', 22: 'windows-1251',
  23: 'windows-1252', 24: 'windows-1256', 25: 'utf-16be', 26: 'utf-8', 27: 'utf-8', 28: 'big5', 29: 'gbk', 30: 'euc-kr',
  31: 'gbk', 32: 'gb18030', 33: 'utf-16le',
};
const latin1 = (b: Uint8Array) => { let s = ''; for (const c of b) s += String.fromCharCode(c); return s; }; // TextDecoder 'iso-8859-1' is windows-1252
const utf32 = (b: Uint8Array, le: boolean) => {
  const v = new DataView(b.buffer, b.byteOffset, b.byteLength & ~3);
  let s = '';
  for (let i = 0; i < v.byteLength; i += 4) { const c = v.getUint32(i, le); s += c <= 0x10ffff && (c < 0xd800 || c > 0xdfff) ? String.fromCodePoint(c) : '\ufffd'; }
  return s;
};

function decodeBlock(eci: number, b: Uint8Array): string {
  if (eci === 0 || eci === 2) return Array.from(b, (c) => (c < 128 ? String.fromCharCode(c) : CP437[c - 128])).join('');
  if (eci === 1 || eci === 3 || eci === 899 || eci === 170) return latin1(b); // 899 = binary: one code point per byte
  if (eci === 34 || eci === 35) return utf32(b, eci === 35);
  return new TextDecoder(LABEL[eci] ?? 'utf-8').decode(b);
}

/** Result text of the engine: plain UTF-8, or the raw-block form (leading 0xFF). */
export function decodeEngineText(raw: Uint8Array): string {
  if (raw[0] !== 0xff) return new TextDecoder('utf-8').decode(raw);
  let s = '';
  for (let i = 1; i + 4 <= raw.length; ) {
    const eci = raw[i]! | (raw[i + 1]! << 8), n = raw[i + 2]! | (raw[i + 3]! << 8);
    s += decodeBlock(eci, raw.subarray(i + 4, i + 4 + n));
    i += 4 + n;
  }
  return s;
}
