/**
 * SigCap REV A — Thermal Label Generator, WebSerial Unit Reader,
 * DYMO LabelWriter 450 Raw ESC/SYN Encoder, and WebUSB / Browser Printing.
 */

import { encodeQr } from './label-qr.js';

// Official OSHW gear polygon extracted from SigCapHW/SigCap.kicad_pcb
// (Symbol:OSHW-Logo2_14.6x12mm_Copper), normalized to height = 1.0, centered at (0,0).
const OSHW_GEAR_POLY = [
  0.0252, -0.5, 0.0675, -0.499, 0.0783, -0.4949, 0.1083, -0.3484,
  0.2107, -0.3056, 0.336, -0.3895, 0.3594, -0.3731, 0.44, -0.2928,
  0.4446, -0.2845, 0.4387, -0.2709, 0.3653, -0.1602, 0.3655, -0.1551,
  0.4098, -0.0493, 0.5522, -0.0214, 0.556, 0.0065, 0.5563, 0.1333,
  0.4133, 0.1633, 0.3667, 0.274, 0.4486, 0.3946, 0.3378, 0.5,
  0.22, 0.4261, 0.1781, 0.446, 0.1609, 0.4499, 0.0967, 0.2992,
  0.0599, 0.2061, 0.106, 0.1664, 0.127, 0.1408, 0.1419, 0.1126,
  0.1504, 0.0821, 0.1523, 0.05, 0.1434, 0.0045, 0.1305, -0.0227,
  0.113, -0.0459, 0.0917, -0.0651, 0.0674, -0.0798, 0.0408, -0.0899,
  0.0129, -0.0951, -0.0157, -0.095, -0.044, -0.0895, -0.0714, -0.0783,
  -0.1076, -0.0513, -0.1281, -0.0262, -0.1424, 0.0011, -0.1505, 0.03,
  -0.1526, 0.0596, -0.1488, 0.0892, -0.1391, 0.1179, -0.1237, 0.1449,
  -0.1026, 0.1694, -0.0599, 0.2061, -0.0707, 0.2349, -0.1609, 0.4499,
  -0.178, 0.4461, -0.22, 0.4261, -0.3378, 0.5, -0.4487, 0.3945,
  -0.3685, 0.273, -0.4133, 0.1633, -0.5563, 0.1333, -0.5542, -0.0174,
  -0.5456, -0.0236, -0.4098, -0.0493, -0.365, -0.159, -0.4318, -0.2593,
  -0.4441, -0.2877, -0.3461, -0.3843, -0.336, -0.3895, -0.3315, -0.3869,
  -0.2107, -0.3056, -0.1083, -0.3484, -0.077, -0.4966,
];

// Verified DYMO LabelWriter 450 geometries from lw450.ppd (300 DPI printable area)
export const LABEL_PRESETS = {
  S0722430: {
    id: 'S0722430',
    dymoCode: 'S0722430 / 99014',
    name: 'S0722430 / 99014 — 54 × 101 mm (Self-Adhesive)',
    widthMm: 101,
    heightMm: 54,
    canvasW: 1108, // printable length along feed @ 300 DPI (93.81 mm)
    canvasH: 608,  // printable width across head @ 300 DPI (76 bytes = 51.48 mm)
    pageHeight600: 2383, // 286 pt * 600 / 72
    pageHeight300: 1192, // 286 pt * 300 / 72
  },
  S0929100: {
    id: 'S0929100',
    dymoCode: 'S0929100 / 30374',
    name: 'S0929100 / 30374 — 51 × 89 mm (Card Stock)',
    widthMm: 89,
    heightMm: 51,
    canvasW: 920,  // printable length along feed @ 300 DPI (77.89 mm)
    canvasH: 552,  // printable width across head @ 300 DPI (69 bytes = 46.74 mm)
    pageHeight600: 2100, // 252 pt * 600 / 72
    pageHeight300: 1050, // 252 pt * 300 / 72
  },
};

export const DEFAULT_UNIT_INFO = {
  board: 'SigCap',
  rev: 'REV A',
  unitId: '',
  mdns: '',
  mac: '',
  module: 'ESP32-S3-MINI-1-N4R2',
  iMvPerA: 40.83,
  vMvPerV: 4.158,
  appBaseUrl: 'https://mawoodmain.github.io/SigCapSW/',
  showOshw: true,
};

export function normalizeMac(raw) {
  const hex = String(raw || '').toUpperCase().replace(/[^0-9A-F]/g, '').slice(0, 12);
  if (hex.length !== 12) return String(raw || '').trim().toUpperCase();
  return hex.match(/.{2}/g).join(':');
}

export function deriveUnitFromMac(mac) {
  const hex = String(mac || '').toUpperCase().replace(/[^0-9A-F]/g, '');
  if (hex.length < 4) return { unitId: '', mdns: '' };
  const suffix = hex.slice(-4);
  return {
    unitId: suffix,
    mdns: `sigcap-${suffix.toLowerCase()}.local`,
  };
}

export function buildConnectUrl(info) {
  const base = (info.appBaseUrl || DEFAULT_UNIT_INFO.appBaseUrl).trim().replace(/\/?$/, '/');
  const host = (info.mdns || '').trim();
  if (!host) return base;
  return `${base}?host=${encodeURIComponent(host)}`;
}

// ---------------------------------------------------------------------------
// Canvas vector drawing helpers
// ---------------------------------------------------------------------------
function roundRectPath(ctx, x, y, w, h, r) {
  const rr = Math.min(r, w / 2, h / 2);
  ctx.beginPath();
  ctx.moveTo(x + rr, y);
  ctx.arcTo(x + w, y, x + w, y + h, rr);
  ctx.arcTo(x + w, y + h, x, y + h, rr);
  ctx.arcTo(x, y + h, x, y, rr);
  ctx.arcTo(x, y, x + w, y, rr);
  ctx.closePath();
}

function fillRoundRect(ctx, x, y, w, h, r, color) {
  roundRectPath(ctx, x, y, w, h, r);
  ctx.fillStyle = color;
  ctx.fill();
}

function strokeRoundRect(ctx, x, y, w, h, r, color, lineWidth) {
  roundRectPath(ctx, x, y, w, h, r);
  ctx.strokeStyle = color;
  ctx.lineWidth = lineWidth;
  ctx.stroke();
}

function drawWaveformIcon(ctx, x0, y0, w, h, color, strokeW) {
  ctx.save();
  ctx.strokeStyle = color;
  ctx.lineWidth = strokeW;
  ctx.lineCap = 'round';
  ctx.lineJoin = 'round';
  ctx.beginPath();
  for (let i = 0; i <= w; i++) {
    const t = i / w;
    let val = Math.sin(2 * Math.PI * t);
    if (t > 0.18 && t < 0.34) {
      val += 0.35 * Math.sin((Math.PI * (t - 0.18)) / 0.16);
    }
    const y = y0 + h / 2 - val * (h * 0.42);
    if (i === 0) ctx.moveTo(x0 + i, y);
    else ctx.lineTo(x0 + i, y);
  }
  ctx.stroke();

  // Dotted zero baseline
  ctx.lineWidth = Math.max(1.5, strokeW * 0.35);
  ctx.beginPath();
  for (let x = x0; x < x0 + w; x += 7) {
    ctx.moveTo(x, y0 + h / 2);
    ctx.lineTo(Math.min(x + 3, x0 + w), y0 + h / 2);
  }
  ctx.stroke();
  ctx.restore();
}

function drawOshwLogo(ctx, cx, cy, gearH, color, labelPx) {
  ctx.save();
  ctx.fillStyle = color;
  const gearCy = cy - Math.round(labelPx * 0.58);
  ctx.beginPath();
  for (let i = 0; i < OSHW_GEAR_POLY.length; i += 2) {
    const px = cx + OSHW_GEAR_POLY[i] * gearH;
    const py = gearCy + OSHW_GEAR_POLY[i + 1] * gearH;
    if (i === 0) ctx.moveTo(px, py);
    else ctx.lineTo(px, py);
  }
  ctx.closePath();
  ctx.fill();

  ctx.font = `700 ${labelPx}px "Liberation Sans", "Inter", Arial, Helvetica, sans-serif`;
  ctx.textAlign = 'center';
  ctx.textBaseline = 'top';
  ctx.fillText('OSHW', cx, gearCy + gearH / 2 + 4);
  ctx.restore();
}

function drawLightningTriangle(ctx, cx, cy, size) {
  const half = size / 2;
  ctx.save();
  ctx.beginPath();
  ctx.moveTo(cx, cy - half);
  ctx.lineTo(cx - half, cy + half);
  ctx.lineTo(cx + half, cy + half);
  ctx.closePath();
  ctx.fillStyle = '#ffffff';
  ctx.fill();
  ctx.lineWidth = Math.max(3, size * 0.095);
  ctx.lineJoin = 'round';
  ctx.strokeStyle = '#000000';
  ctx.stroke();

  const s = size / 44;
  ctx.beginPath();
  ctx.moveTo(cx + 1 * s, cy - half + 9 * s);
  ctx.lineTo(cx - 6 * s, cy + 2 * s);
  ctx.lineTo(cx + 1 * s, cy + 2 * s);
  ctx.lineTo(cx - 2 * s, cy + half - 6 * s);
  ctx.lineTo(cx + 7 * s, cy - 1 * s);
  ctx.lineTo(cx, cy - 1 * s);
  ctx.closePath();
  ctx.fillStyle = '#000000';
  ctx.fill();
  ctx.restore();
}

function drawFitText(ctx, text, x, y, maxW, fontTemplate, startPx, minPx, align = 'left') {
  let px = startPx;
  ctx.textAlign = align;
  while (px >= minPx) {
    ctx.font = fontTemplate(px);
    if (ctx.measureText(text).width <= maxW) break;
    px -= 1;
  }
  ctx.fillText(text, x, y);
  return px;
}

/**
 * Render crisp 300 DPI 1-bit monochrome SigCap thermal label onto an HTMLCanvasElement.
 */
export function renderSigCapLabel(canvas, rawInfo, presetId = 'S0722430', { binarize = true } = {}) {
  const preset = LABEL_PRESETS[presetId] || LABEL_PRESETS.S0722430;
  const info = { ...DEFAULT_UNIT_INFO, ...rawInfo };
  const isLarge = preset.id === 'S0722430';

  const W = preset.canvasW;
  const H = preset.canvasH;
  canvas.width = W;
  canvas.height = H;

  const ctx = canvas.getContext('2d', { willReadFrequently: true });
  ctx.fillStyle = '#ffffff';
  ctx.fillRect(0, 0, W, H);

  const sans = (px, weight = 700) => `${weight} ${px}px "Liberation Sans", "Inter", "Segoe UI", Arial, sans-serif`;
  const narrow = (px, weight = 700) => `${weight} ${px}px "Liberation Sans Narrow", "Arial Narrow", "Liberation Sans", Arial, sans-serif`;
  const mono = (px, weight = 700) => `${weight} ${px}px "DejaVu Sans Mono", "IBM Plex Mono", "Liberation Mono", Consolas, monospace`;

  const rev = (info.rev || 'REV A').replace(/_/g, ' ').toUpperCase();
  const mac = normalizeMac(info.mac || '') || 'XX:XX:XX:XX:XX:XX';
  const mdns = (info.mdns || '').trim() || 'sigcap-xxxx.local';
  const derivedUid = deriveUnitFromMac(info.mac || '').unitId;
  const unitId = ((info.unitId || derivedUid || 'XXXX').trim()).toUpperCase().slice(0, 6);
  const iMv = Number.isFinite(Number(info.iMvPerA)) ? Number(info.iMvPerA) : DEFAULT_UNIT_INFO.iMvPerA;
  const vMv = Number.isFinite(Number(info.vMvPerV)) ? Number(info.vMvPerV) : DEFAULT_UNIT_INFO.vMvPerV;
  const hasRealHost = Boolean((info.mdns || '').trim());
  const qrUrl = buildConnectUrl({ ...info, mdns: hasRealHost ? mdns : '' });

  const M = isLarge ? 10 : 8;
  const R = isLarge ? 18 : 16;
  const HDR_H = isLarge ? 114 : 104;

  // Outer border frame
  strokeRoundRect(ctx, M + 2, M + 2, W - 2 * M - 4, H - 2 * M - 4, R, '#000000', 4);

  // Header black bar (rounded top, flat bottom)
  fillRoundRect(ctx, M, M, W - 2 * M, HDR_H, R, '#000000');
  ctx.fillStyle = '#000000';
  ctx.fillRect(M, M + HDR_H - 22, W - 2 * M, 22);

  // Waveform icon
  drawWaveformIcon(ctx, M + (isLarge ? 24 : 20), M + (isLarge ? 24 : 22), isLarge ? 72 : 62, isLarge ? 64 : 58, '#ffffff', isLarge ? 5 : 4);

  // UNIT ID pill on far right
  const uidW = isLarge ? 216 : 186;
  const uidX = W - M - (isLarge ? 20 : 16) - uidW;
  const uidY = M + (isLarge ? 15 : 14);
  const uidH = HDR_H - (isLarge ? 30 : 28);

  // Official OSHW gear mark in header
  const oshwCx = isLarge ? Math.round(uidX - 94) : Math.round(uidX - 70);
  const oshwLeft = info.showOshw !== false ? oshwCx - (isLarge ? 42 : 36) : uidX;

  // SIGCAP title & subtitle (auto-fit subtitle so it never crowds OSHW mark across OS fonts)
  ctx.fillStyle = '#ffffff';
  ctx.textBaseline = 'top';
  ctx.textAlign = 'left';
  ctx.font = sans(isLarge ? 62 : 56, 700);
  const titleX = M + (isLarge ? 114 : 98);
  ctx.fillText('SIGCAP', titleX, M + (isLarge ? 10 : 10));
  const titleW = ctx.measureText('SIGCAP').width;

  const subMaxW = Math.max(180, oshwLeft - (titleX + 2) - 16);
  drawFitText(
    ctx,
    'POWER SIGNATURE CAPTURE  ·  ISOLATED AC V/I',
    titleX + 2,
    M + (isLarge ? 80 : 73),
    subMaxW,
    (p) => sans(p, 700),
    isLarge ? 20 : 17,
    12,
    'left',
  );

  // REV pill next to SIGCAP
  const revX = Math.round(titleX + titleW + (isLarge ? 18 : 14));
  const revW = isLarge ? 132 : 122;
  const revH = isLarge ? 48 : 44;
  const revY = M + (isLarge ? 18 : 16);
  fillRoundRect(ctx, revX, revY, revW, revH, 9, '#ffffff');
  ctx.fillStyle = '#000000';
  ctx.font = mono(isLarge ? 30 : 27, 700);
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  ctx.fillText(rev, revX + revW / 2, revY + revH / 2 + 1);

  fillRoundRect(ctx, uidX, uidY, uidW, uidH, 11, '#ffffff');
  ctx.fillStyle = '#000000';
  ctx.textAlign = 'center';
  ctx.textBaseline = 'top';
  ctx.font = sans(isLarge ? 16 : 15, 700);
  ctx.fillText('UNIT ID', uidX + uidW / 2, uidY + (isLarge ? 8 : 7));
  ctx.textBaseline = 'middle';
  drawFitText(ctx, unitId, uidX + uidW / 2, uidY + uidH * 0.65, uidW - 18, (p) => mono(p, 700), isLarge ? 46 : 42, 24, 'center');

  if (info.showOshw !== false) {
    drawOshwLogo(ctx, oshwCx, M + HDR_H / 2 + 3, isLarge ? 60 : 54, '#ffffff', isLarge ? 18 : 16);
  }

  // Body split
  const BODY_TOP = M + HDR_H;
  const BODY_BOT = H - M;
  const QR_COL_W = isLarge ? 424 : 364;
  const DIV_X = W - M - QR_COL_W;

  ctx.strokeStyle = '#000000';
  ctx.lineWidth = 3;
  ctx.beginPath();
  ctx.moveTo(DIV_X, BODY_TOP + 16);
  ctx.lineTo(DIV_X, BODY_BOT - 16);
  ctx.stroke();

  // -------------------------------------------------------------------------
  // RIGHT COLUMN: QR CODE + CAPTION
  // -------------------------------------------------------------------------
  const qr = encodeQr(qrUrl, 'M');
  const maxQrPx = QR_COL_W - (isLarge ? 60 : 48);
  const maxQrH = BODY_BOT - BODY_TOP - (isLarge ? 136 : 122);
  const modPx = Math.max(4, Math.floor(Math.min(maxQrPx, maxQrH) / qr.size));
  const qrPx = qr.size * modPx;
  const qrX0 = Math.round(DIV_X + (QR_COL_W - qrPx) / 2);
  const qrY0 = BODY_TOP + (isLarge ? 28 : 24);

  ctx.fillStyle = '#000000';
  for (let r = 0; r < qr.size; r++) {
    for (let c = 0; c < qr.size; c++) {
      if (qr.modules[r][c]) {
        ctx.fillRect(qrX0 + c * modPx, qrY0 + r * modPx, modPx, modPx);
      }
    }
  }

  const qrCx = DIV_X + QR_COL_W / 2;
  const capY = qrY0 + qrPx + (isLarge ? 20 : 16);
  ctx.fillStyle = '#000000';
  ctx.textAlign = 'center';
  ctx.textBaseline = 'top';
  ctx.font = sans(isLarge ? 24 : 22, 700);
  ctx.fillText('SCAN TO CONNECT', qrCx, capY);

  const cleanBase = (info.appBaseUrl || DEFAULT_UNIT_INFO.appBaseUrl).replace(/^https?:\/\//i, '').replace(/\/+$/, '');
  drawFitText(ctx, cleanBase, qrCx, capY + (isLarge ? 32 : 29), QR_COL_W - 22, (p) => narrow(p, 700), isLarge ? 21 : 19, 13, 'center');
  drawFitText(ctx, hasRealHost ? `?host=${mdns}` : '?host=sigcap-xxxx.local', qrCx, capY + (isLarge ? 59 : 53), QR_COL_W - 22, (p) => mono(p, 700), isLarge ? 18 : 16, 11, 'center');

  // -------------------------------------------------------------------------
  // LEFT COLUMN: DEVICE IDENTITY & BENCH SPECS
  // -------------------------------------------------------------------------
  const LX = M + (isLarge ? 26 : 22);
  const RX = DIV_X - (isLarge ? 24 : 20);
  const colW = RX - LX;
  let y = BODY_TOP + (isLarge ? 24 : 20);

  ctx.fillStyle = '#000000';
  ctx.textAlign = 'left';
  ctx.textBaseline = 'top';

  // Section 1: HOST / mDNS
  ctx.font = sans(isLarge ? 17 : 16, 700);
  ctx.fillText('HOST / mDNS', LX, y);
  y += isLarge ? 24 : 22;
  drawFitText(ctx, mdns, LX, y, colW, (p) => mono(p, 700), isLarge ? 34 : 30, 20, 'left');
  y += isLarge ? 48 : 44;

  ctx.lineWidth = 2;
  ctx.beginPath();
  ctx.moveTo(LX, y);
  ctx.lineTo(RX, y);
  ctx.stroke();
  y += isLarge ? 17 : 15;

  // Section 2: MAC / USB SERIAL
  ctx.font = sans(isLarge ? 17 : 16, 700);
  ctx.fillText(isLarge ? 'MAC / USB SERIAL  (VID 303A:1001 · USB-C 5V)' : 'MAC / USB SERIAL  (VID 303A:1001)', LX, y);
  y += isLarge ? 24 : 22;
  drawFitText(ctx, mac, LX, y, colW, (p) => mono(p, 700), isLarge ? 29 : 26, 18, 'left');
  y += isLarge ? 44 : 40;

  ctx.lineWidth = 2;
  ctx.beginPath();
  ctx.moveTo(LX, y);
  ctx.lineTo(RX, y);
  ctx.stroke();
  y += isLarge ? 17 : 15;

  // Section 3: HARDWARE
  ctx.font = sans(isLarge ? 17 : 16, 700);
  ctx.fillText('HARDWARE', LX, y + 2);
  const hwText = isLarge
    ? `${info.module || 'ESP32-S3-MINI-1-N4R2'} (4M/2M) · 2× ADS8681W 16b`
    : `${info.module || 'ESP32-S3-MINI-1-N4R2'} · 2× ADS8681W`;
  drawFitText(ctx, hwText, LX + (isLarge ? 114 : 104), y, colW - (isLarge ? 114 : 104), (p) => narrow(p, 700), isLarge ? 22 : 20, 15, 'left');
  y += isLarge ? 36 : 32;

  // Section 4: BNC OUTPUTS spec box
  const boxY = y + 2;
  const boxH = isLarge ? 110 : 98;
  const hdrBarH = isLarge ? 34 : 30;
  strokeRoundRect(ctx, LX, boxY, colW, boxH, 10, '#000000', 3);
  fillRoundRect(ctx, LX, boxY, colW, hdrBarH, 10, '#000000');
  ctx.fillStyle = '#000000';
  ctx.fillRect(LX, boxY + hdrBarH - 12, colW, 12);

  ctx.fillStyle = '#ffffff';
  const bncTitle = isLarge
    ? 'BNC OUTPUTS — 1 MΩ SCOPE INPUT ONLY (DO NOT USE 50 Ω)'
    : 'BNC OUTPUTS — 1 MΩ SCOPE INPUT ONLY (NO 50 Ω)';
  drawFitText(ctx, bncTitle, LX + 13, boxY + (isLarge ? 7 : 6), colW - 26, (p) => narrow(p, 700), isLarge ? 19 : 17, 13, 'left');

  ctx.fillStyle = '#000000';
  const r1Y = boxY + (isLarge ? 44 : 39);
  const r2Y = boxY + (isLarge ? 76 : 67);
  const valX = LX + (isLarge ? 150 : 134);
  const noteX = LX + (isLarge ? 332 : 292);

  ctx.font = sans(isLarge ? 20 : 18, 700);
  ctx.fillText('J2 CURRENT:', LX + 13, r1Y);
  ctx.fillText('J3 VOLTAGE:', LX + 13, r2Y);

  ctx.font = mono(isLarge ? 22 : 20, 700);
  ctx.fillText(`${iMv.toFixed(2)} mV/A`, valX, r1Y - 1);
  ctx.fillText(`${vMv.toFixed(3)} mV/V`, valX, r2Y - 1);

  ctx.font = narrow(isLarge ? 20 : 18, 700);
  ctx.fillText('(±50 A pk · 10 A cont)', noteX, r1Y);
  ctx.fillText('(±480 V pk · ~300 kHz)', noteX, r2Y);

  y = boxY + boxH + (isLarge ? 22 : 18);

  // Section 5: Safety Warning + Repo
  const triSize = isLarge ? 44 : 38;
  drawLightningTriangle(ctx, LX + Math.round(triSize / 2), y + Math.round(triSize / 2) + 2, triSize);
  const warnX = LX + triSize + 12;
  drawFitText(
    ctx,
    isLarge ? 'HAZARDOUS MAINS ON J1/P1 · BOND CHASSIS EARTH H1' : 'HAZARDOUS MAINS ON J1/P1 · BOND EARTH H1',
    warnX,
    y + 1,
    RX - warnX,
    (p) => narrow(p, 700),
    isLarge ? 21 : 19,
    14,
    'left',
  );
  drawFitText(ctx, 'github.com/MAWoodMain/SigCapHW', warnX, y + (isLarge ? 29 : 26), RX - warnX, (p) => mono(p, 400), isLarge ? 19 : 17, 13, 'left');

  // Pure 1-bit monochrome thermal binarization so preview == exact thermal dots
  if (binarize) {
    const imgData = ctx.getImageData(0, 0, W, H);
    const d = imgData.data;
    for (let i = 0; i < d.length; i += 4) {
      const lum = (d[i] * 77 + d[i + 1] * 150 + d[i + 2] * 29) >> 8;
      const v = lum > 145 ? 255 : 0;
      d[i] = v;
      d[i + 1] = v;
      d[i + 2] = v;
      d[i + 3] = 255;
    }
    ctx.putImageData(imgData, 0, 0);
  }

  return { qrUrl, qrVersion: qr.version, qrSize: qr.size, preset };
}

// ---------------------------------------------------------------------------
// DYMO LabelWriter 450 raw ESC/SYN encoder (CLabelWriterDriver400 protocol)
// ---------------------------------------------------------------------------

/**
 * Encode a portrait 1-bit monochrome bitmap (blackPixels[y*w + x] = 1 for black, 0 for white)
 * into a DYMO LabelWriter 450 raw command stream.
 */
export function encodeDymoLw450FromPortrait(blackPixels, w, h, presetId = 'S0722430', { highRes600 = true, density = 'normal' } = {}) {
  const preset = LABEL_PRESETS[presetId] || LABEL_PRESETS.S0722430;
  if (w % 8 !== 0) throw new Error(`Portrait width (${w}) must be a multiple of 8`);
  const rowBytesLen = w / 8;
  if (rowBytesLen > 84) throw new Error(`Width exceeds DYMO LW450 max 672 dots (${w})`);

  const ESC = 0x1b;
  const SYN = 0x16;
  const chunks = [];

  // 1. StartDoc (CLabelWriterDriver400)
  const reset = new Uint8Array(156);
  reset.fill(ESC);
  chunks.push(reset);
  chunks.push(new Uint8Array([ESC, 0x51, 0x00, 0x00])); // ESC Q 0 0 (LineTab = 0)
  chunks.push(new Uint8Array([ESC, 0x42, 0x00]));       // ESC B 0   (DotTab = 0)

  const pageHeight = highRes600 ? preset.pageHeight600 : preset.pageHeight300;
  const repeatY = highRes600 ? 2 : 1;
  chunks.push(new Uint8Array([ESC, highRes600 ? 0x69 : 0x68])); // ESC i (300x600) or ESC h (300x300)

  const densityMap = { light: 0x63, medium: 0x64, normal: 0x65, dark: 0x67 };
  chunks.push(new Uint8Array([ESC, densityMap[density] || 0x65]));

  // 2. StartPage (ESC L hi lo)
  chunks.push(new Uint8Array([ESC, 0x4c, (pageHeight >> 8) & 0xff, pageHeight & 0xff]));

  let emptyLines = 0;
  let lastBpl = -1;
  const rowBuf = new Uint8Array(rowBytesLen);

  const flushSkip = (count) => {
    while (count > 0) {
      const step = Math.min(count, 255);
      chunks.push(new Uint8Array([ESC, 0x66, 0x01, step]));
      count -= step;
    }
  };

  for (let y = 0; y < h; y++) {
    const rowOff = y * w;
    for (let bx = 0; bx < rowBytesLen; bx++) {
      let val = 0;
      const baseX = rowOff + bx * 8;
      for (let bit = 0; bit < 8; bit++) {
        if (blackPixels[baseX + bit]) val |= 1 << (7 - bit);
      }
      rowBuf[bx] = val;
    }

    let lead = 0;
    while (lead < rowBytesLen && rowBuf[lead] === 0) lead++;
    if (lead === rowBytesLen) {
      emptyLines += repeatY;
      continue;
    }

    let trail = 0;
    while (trail < rowBytesLen - lead && rowBuf[rowBytesLen - 1 - trail] === 0) trail++;
    const dataLen = rowBytesLen - lead - trail;
    const payload = rowBuf.slice(lead, lead + dataLen);

    for (let r = 0; r < repeatY; r++) {
      if (emptyLines > 0) {
        flushSkip(emptyLines);
        emptyLines = 0;
      }
      chunks.push(new Uint8Array([ESC, 0x42, lead]));
      if (lastBpl !== dataLen) {
        chunks.push(new Uint8Array([ESC, 0x44, dataLen]));
        lastBpl = dataLen;
      }
      const line = new Uint8Array(1 + dataLen);
      line[0] = SYN;
      line.set(payload, 1);
      chunks.push(line);
    }
  }

  // 3. EndPage (short form feed) + EndDoc (form feed to tear bar)
  chunks.push(new Uint8Array([ESC, 0x47, ESC, 0x45]));

  let total = 0;
  for (const c of chunks) total += c.length;
  const out = new Uint8Array(total);
  let pos = 0;
  for (const c of chunks) {
    out.set(c, pos);
    pos += c.length;
  }
  return out;
}

/**
 * Rotate a rendered landscape canvas 90° CCW to portrait and encode as DYMO LW450 raw bytes.
 */
export function encodeDymoLw450FromCanvas(canvas, presetId = 'S0722430', opts = {}) {
  const lw = canvas.width;
  const lh = canvas.height;
  const ctx = canvas.getContext('2d', { willReadFrequently: true });
  const rgba = ctx.getImageData(0, 0, lw, lh).data;

  // Rotate 90 deg CCW: portrait width = lh, portrait height = lw
  // portrait(px, py) = landscape(lw - 1 - py, px)
  const pw = lh;
  const ph = lw;
  const black = new Uint8Array(pw * ph);
  for (let py = 0; py < ph; py++) {
    const lx = lw - 1 - py;
    for (let px = 0; px < pw; px++) {
      const ly = px;
      const idx = (ly * lw + lx) * 4;
      const lum = (rgba[idx] * 77 + rgba[idx + 1] * 150 + rgba[idx + 2] * 29) >> 8;
      if (lum < 145) black[py * pw + px] = 1;
    }
  }
  return encodeDymoLw450FromPortrait(black, pw, ph, presetId, opts);
}

// ---------------------------------------------------------------------------
// WebSerial: Read live SigCap unit identity via `api status`
// Uses a single continuous reader pump + `sigcap>` prompt sync (matching SigCapSW)
// so bytes are never lost to orphaned Promise.race() reads.
// ---------------------------------------------------------------------------
export async function readSigCapUnitOverWebSerial({ allPorts = false, onStatus } = {}) {
  if (!('serial' in navigator)) {
    throw new Error('WebSerial is not supported in this browser (use Chrome, Edge, or Brave).');
  }
  onStatus?.('Select SigCap USB-C port (303A:1001)…');
  const port = await navigator.serial.requestPort(
    allPorts ? {} : { filters: [{ usbVendorId: 0x303a, usbProductId: 0x1001 }] },
  );

  if (!port.readable || !port.writable) {
    await port.open({ baudRate: 115200 });
  }
  try {
    await port.setSignals?.({ dataTerminalReady: false, requestToSend: false });
  } catch {
    // Ignore platforms that do not expose DTR/RTS
  }

  if (!port.readable || !port.writable) {
    throw new Error('Serial port streams unavailable.');
  }

  const reader = port.readable.getReader();
  const writer = port.writable.getWriter();
  const decoder = new TextDecoder();
  const encoder = new TextEncoder();

  let rxBuf = '';
  let closed = false;
  let waiters = [];

  const notifyWaiters = () => {
    for (const w of [...waiters]) w.check();
  };

  const pumpPromise = (async () => {
    try {
      while (!closed) {
        const { value, done } = await reader.read();
        if (done) break;
        if (value && value.length > 0) {
          rxBuf += decoder.decode(value, { stream: true }).replace(/\r\n/g, '\n').replace(/\r/g, '\n');
          notifyWaiters();
        }
      }
    } catch {
      // Cancelled on clean close or port unplugged
    }
  })();

  const writeLine = async (cmd) => {
    // Single LF (\n) avoids double-prompting esp_console in dumb mode
    await writer.write(encoder.encode(cmd.trim() + '\n'));
  };

  const waitFor = (predicate, timeoutMs, label) =>
    new Promise((resolve, reject) => {
      if (predicate(rxBuf)) {
        resolve(rxBuf);
        return;
      }
      const timer = setTimeout(() => {
        waiters = waiters.filter((w) => w !== waiter);
        reject(new Error(`USB timeout waiting for ${label}`));
      }, timeoutMs);
      const waiter = {
        check: () => {
          if (predicate(rxBuf)) {
            clearTimeout(timer);
            waiters = waiters.filter((w) => w !== waiter);
            resolve(rxBuf);
          }
        },
      };
      waiters.push(waiter);
    });

  try {
    // Step 1: Sync with `sigcap>` console prompt (handles freshly flashed/booting boards)
    onStatus?.('Syncing with SigCap USB console…');
    const syncDeadline = Date.now() + 6000;
    let synced = false;
    while (Date.now() < syncDeadline) {
      rxBuf = '';
      await writeLine('');
      try {
        await waitFor((b) => b.includes('sigcap>'), 700, 'sigcap> prompt');
        await new Promise((r) => setTimeout(r, 80));
        rxBuf = '';
        synced = true;
        break;
      } catch {
        // Retry until boot log finishes
      }
    }
    if (!synced) {
      throw new Error('No response from SigCap USB console (expected "sigcap>" prompt). Confirm SigCapFW is running and tap SW1 (RST) if needed.');
    }

    // Step 2: Query machine JSON status
    onStatus?.('Querying unit identity (`api status`)…');
    rxBuf = '';
    await writeLine('api status');
    const text = await waitFor(
      (b) => b.includes('BEGIN_JSON\n') && b.indexOf('\nEND_JSON', b.indexOf('BEGIN_JSON\n')) >= 0,
      5000,
      'api status JSON',
    );
    const startIdx = text.indexOf('BEGIN_JSON\n');
    const endIdx = text.indexOf('\nEND_JSON', startIdx);
    const rawJson = text.slice(startIdx + 'BEGIN_JSON\n'.length, endIdx).trim();
    const data = JSON.parse(rawJson);

    const mac = normalizeMac(data.mac || '');
    const derived = deriveUnitFromMac(mac);
    const mdns = data.wifi?.mdns_name || derived.mdns;
    const hostname = data.wifi?.hostname || mdns.replace(/\.local$/i, '');
    const unitId = hostname.includes('-') ? hostname.split('-').pop().toUpperCase() : derived.unitId;
    const cal = data.calibration || {};
    const ip = data.wifi?.ip && data.wifi.ip !== '0.0.0.0' ? data.wifi.ip : '';

    return {
      board: data.board || 'SigCap',
      rev: (data.rev || 'REV_A').replace(/_/g, ' '),
      module: data.module || 'ESP32-S3-MINI-1-N4R2',
      fwVersion: data.fw_version || '',
      mac,
      unitId,
      mdns,
      ip,
      iMvPerA: typeof cal.i_v_per_a === 'number' ? +(cal.i_v_per_a * 1000).toFixed(3) : DEFAULT_UNIT_INFO.iMvPerA,
      vMvPerV: typeof cal.v_v_per_v === 'number' ? +(cal.v_v_per_v * 1000).toFixed(4) : DEFAULT_UNIT_INFO.vMvPerV,
      calibrated: Boolean(cal.valid),
      raw: data,
    };
  } finally {
    closed = true;
    try {
      await reader.cancel();
    } catch { /* ignore */ }
    try {
      await pumpPromise;
    } catch { /* ignore */ }
    try {
      reader.releaseLock();
    } catch { /* ignore */ }
    try {
      writer.releaseLock();
    } catch { /* ignore */ }
    try {
      await port.close();
    } catch { /* ignore */ }
  }
}

// ---------------------------------------------------------------------------
// WebUSB: Direct raw printing to DYMO LabelWriter 450 (VID 0x0922)
// ---------------------------------------------------------------------------
export async function printDymoWebUsb(dymoBytes, { onStatus } = {}) {
  if (!('usb' in navigator)) {
    throw new Error('WebUSB is not supported in this browser. Use Browser Print or Download .dymo instead.');
  }
  onStatus?.('Select DYMO LabelWriter 450 USB printer…');
  const device = await navigator.usb.requestDevice({
    filters: [{ vendorId: 0x0922 }],
  });

  await device.open();
  try {
    if (device.configuration === null) {
      await device.selectConfiguration(1);
    }
    const iface = device.configuration.interfaces.find((i) =>
      i.alternates.some((a) => a.interfaceClass === 7 || a.endpoints.some((e) => e.direction === 'out')),
    ) || device.configuration.interfaces[0];

    if (!iface) throw new Error('No printable USB interface found on DYMO device.');

    try {
      await device.claimInterface(iface.interfaceNumber);
    } catch (err) {
      throw new Error(
        `Could not claim DYMO USB interface (${err.message || err}). On Linux/macOS/Windows, the OS printer driver (usblp/CUPS) often owns the USB port — use "Print (Browser)" or download the .dymo file and print via lp -o raw.`,
      );
    }

    const alt = iface.alternate || iface.alternates[0];
    const epOut = alt.endpoints.find((e) => e.direction === 'out' && e.type === 'bulk')
      || alt.endpoints.find((e) => e.direction === 'out');
    if (!epOut) throw new Error('No Bulk OUT endpoint found on DYMO printer.');

    const CHUNK = 4096;
    for (let off = 0; off < dymoBytes.length; off += CHUNK) {
      const slice = dymoBytes.subarray(off, Math.min(off + CHUNK, dymoBytes.length));
      const pct = Math.round(((off + slice.length) / dymoBytes.length) * 100);
      onStatus?.(`Sending to ${device.productName || 'DYMO LabelWriter'} (${pct}%)…`);
      const res = await device.transferOut(epOut.endpointNumber, slice);
      if (res.status !== 'ok') {
        throw new Error(`USB transferOut failed with status: ${res.status}`);
      }
    }

    onStatus?.(`Printed ${dymoBytes.length.toLocaleString()} bytes to ${device.productName || 'DYMO LabelWriter'}.`);
    await device.releaseInterface(iface.interfaceNumber);
  } finally {
    try {
      await device.close();
    } catch { /* ignore */ }
  }
}

// ---------------------------------------------------------------------------
// Browser OS Print (window.print with exact physical @page label dimensions)
// ---------------------------------------------------------------------------
export function printCanvasInBrowser(canvas, presetId = 'S0722430') {
  const preset = LABEL_PRESETS[presetId] || LABEL_PRESETS.S0722430;
  const dataUrl = canvas.toDataURL('image/png');

  let styleEl = document.getElementById('sigcap-dynamic-print-style');
  if (!styleEl) {
    styleEl = document.createElement('style');
    styleEl.id = 'sigcap-dynamic-print-style';
    document.head.appendChild(styleEl);
  }
  styleEl.textContent = `
    @media print {
      @page {
        size: ${preset.widthMm}mm ${preset.heightMm}mm;
        margin: 0;
      }
      html, body {
        margin: 0 !important;
        padding: 0 !important;
        background: #ffffff !important;
        width: ${preset.widthMm}mm !important;
        height: ${preset.heightMm}mm !important;
        overflow: hidden !important;
      }
      body > *:not(#sigcap-print-sheet) {
        display: none !important;
      }
      #sigcap-print-sheet {
        display: flex !important;
        align-items: center;
        justify-content: center;
        width: ${preset.widthMm}mm;
        height: ${preset.heightMm}mm;
        margin: 0;
        padding: 1.5mm;
        box-sizing: border-box;
        background: #ffffff;
      }
      #sigcap-print-sheet img {
        max-width: 100%;
        max-height: 100%;
        width: auto;
        height: auto;
        image-rendering: pixelated;
      }
    }
  `;

  let sheet = document.getElementById('sigcap-print-sheet');
  if (!sheet) {
    sheet = document.createElement('div');
    sheet.id = 'sigcap-print-sheet';
    sheet.style.display = 'none';
    document.body.appendChild(sheet);
  }
  sheet.innerHTML = '';
  const img = document.createElement('img');
  img.src = dataUrl;
  img.alt = 'SigCap Unit Label';
  sheet.appendChild(img);

  img.onload = () => {
    window.print();
  };
  if (img.complete) {
    window.print();
  }
}

export function triggerDownload(blob, filename) {
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  document.body.appendChild(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}
