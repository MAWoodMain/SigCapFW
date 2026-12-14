/**
 * Self-contained ISO/IEC 18004 QR Code encoder (Byte mode, Versions 1..10, EC L/M/Q/H).
 * Zero external dependencies — designed for SigCap Web Flasher label generation.
 */

// Error correction levels (ISO format bits: L=1, M=0, Q=3, H=2)
export const EC_LEVEL = {
  L: { index: 0, formatBits: 1 },
  M: { index: 1, formatBits: 0 },
  Q: { index: 2, formatBits: 3 },
  H: { index: 3, formatBits: 2 },
};

// [ecCodewordsPerBlock, numBlocks] indexed by [ecIndex][version] for versions 1..10
const EC_CODEWORDS_PER_BLOCK = [
  // L
  [0, 7, 10, 15, 20, 26, 18, 20, 24, 30, 18],
  // M
  [0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26],
  // Q
  [0, 13, 22, 18, 26, 18, 24, 18, 22, 20, 24],
  // H
  [0, 17, 28, 22, 16, 22, 28, 26, 26, 24, 28],
];

const NUM_ERROR_CORRECTION_BLOCKS = [
  // L
  [0, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4],
  // M
  [0, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5],
  // Q
  [0, 1, 1, 2, 2, 4, 4, 6, 6, 8, 8],
  // H
  [0, 1, 1, 2, 4, 4, 4, 5, 6, 8, 8],
];

function getNumRawDataModules(ver) {
  let result = (16 * ver + 128) * ver + 64;
  if (ver >= 2) {
    const numAlign = Math.floor(ver / 7) + 2;
    result -= (25 * numAlign - 10) * numAlign - 55;
    if (ver >= 7) result -= 36;
  }
  return result;
}

function getNumDataCodewords(ver, ecIdx) {
  return (
    Math.floor(getNumRawDataModules(ver) / 8) -
    EC_CODEWORDS_PER_BLOCK[ecIdx][ver] * NUM_ERROR_CORRECTION_BLOCKS[ecIdx][ver]
  );
}

function getAlignmentPatternPositions(ver) {
  if (ver === 1) return [];
  const numAlign = Math.floor(ver / 7) + 2;
  const step = Math.floor((ver * 8 + numAlign * 3 + 5) / (numAlign * 4 - 4)) * 2;
  const result = [6];
  for (let pos = ver * 4 + 10; result.length < numAlign; pos -= step) {
    result.splice(1, 0, pos);
  }
  return result;
}

function gfMul(x, y) {
  let z = 0;
  for (let i = 7; i >= 0; i--) {
    z = (z << 1) ^ ((z >>> 7) * 0x11d);
    z ^= ((y >>> i) & 1) * x;
  }
  return z;
}

function rsComputeDivisor(degree) {
  const result = new Uint8Array(degree);
  result[degree - 1] = 1;
  let root = 1;
  for (let i = 0; i < degree; i++) {
    for (let j = 0; j < result.length; j++) {
      result[j] = gfMul(result[j], root);
      if (j + 1 < result.length) result[j] ^= result[j + 1];
    }
    root = gfMul(root, 0x02);
  }
  return result;
}

function rsComputeRemainder(data, divisor) {
  const result = new Uint8Array(divisor.length);
  for (const b of data) {
    const factor = b ^ result[0];
    result.copyWithin(0, 1);
    result[result.length - 1] = 0;
    for (let i = 0; i < divisor.length; i++) {
      result[i] ^= gfMul(divisor[i], factor);
    }
  }
  return result;
}

function appendBits(val, len, bitBuf) {
  for (let i = len - 1; i >= 0; i--) {
    bitBuf.push((val >>> i) & 1);
  }
}

function addEccAndInterleave(data, ver, ecIdx) {
  const numBlocks = NUM_ERROR_CORRECTION_BLOCKS[ecIdx][ver];
  const blockEccLen = EC_CODEWORDS_PER_BLOCK[ecIdx][ver];
  const rawCodewords = Math.floor(getNumRawDataModules(ver) / 8);
  const numShortBlocks = numBlocks - (rawCodewords % numBlocks);
  const shortBlockLen = Math.floor(rawCodewords / numBlocks);

  const blocks = [];
  const rsDiv = rsComputeDivisor(blockEccLen);
  let k = 0;
  for (let i = 0; i < numBlocks; i++) {
    const datLen = shortBlockLen - blockEccLen + (i < numShortBlocks ? 0 : 1);
    const dat = data.subarray(k, k + datLen);
    k += datLen;
    const ecc = rsComputeRemainder(dat, rsDiv);
    const blk = new Uint8Array(shortBlockLen + 1);
    blk.set(dat, 0);
    if (i < numShortBlocks) {
      blk[datLen] = 0;
      blk.set(ecc, datLen + 1);
    } else {
      blk.set(ecc, datLen);
    }
    blocks.push({ blk, short: i < numShortBlocks, datLen });
  }

  const out = new Uint8Array(rawCodewords);
  let outIdx = 0;
  for (let i = 0; i < shortBlockLen + 1; i++) {
    for (let j = 0; j < numBlocks; j++) {
      const b = blocks[j];
      if (i === b.datLen && b.short) continue;
      out[outIdx++] = b.blk[i];
    }
  }
  return out;
}

function computePenalty(modules, size) {
  let result = 0;

  // Adjacent modules in row having same color
  for (let y = 0; y < size; y++) {
    let runColor = false;
    let runX = 0;
    const hist = [0, 0, 0, 0, 0, 0, 0];
    for (let x = 0; x < size; x++) {
      const color = modules[y][x] === 1;
      if (color === runColor) {
        runX++;
        if (runX === 5) result += 3;
        else if (runX > 5) result += 1;
      } else {
        finderAddHistory(runX, hist);
        if (!color) result += finderCountPatterns(hist) * 40;
        runColor = color;
        runX = 1;
      }
    }
    result += finderTerminateAndCount(runColor, runX, hist, size) * 40;
  }

  // Adjacent modules in column having same color
  for (let x = 0; x < size; x++) {
    let runColor = false;
    let runY = 0;
    const hist = [0, 0, 0, 0, 0, 0, 0];
    for (let y = 0; y < size; y++) {
      const color = modules[y][x] === 1;
      if (color === runColor) {
        runY++;
        if (runY === 5) result += 3;
        else if (runY > 5) result += 1;
      } else {
        finderAddHistory(runY, hist);
        if (!color) result += finderCountPatterns(hist) * 40;
        runColor = color;
        runY = 1;
      }
    }
    result += finderTerminateAndCount(runColor, runY, hist, size) * 40;
  }

  // 2x2 blocks of same color
  for (let y = 0; y < size - 1; y++) {
    for (let x = 0; x < size - 1; x++) {
      const c = modules[y][x];
      if (c === modules[y][x + 1] && c === modules[y + 1][x] && c === modules[y + 1][x + 1]) {
        result += 3;
      }
    }
  }

  // Balance of dark and light modules
  let dark = 0;
  for (let y = 0; y < size; y++) {
    for (let x = 0; x < size; x++) {
      if (modules[y][x]) dark++;
    }
  }
  const total = size * size;
  const k = Math.ceil(Math.abs(dark * 20 - total * 10) / total) - 1;
  result += Math.max(0, k) * 10;

  return result;
}

function finderAddHistory(currentRunLen, hist) {
  if (hist[0] === 0) currentRunLen += 0;
  for (let i = 6; i >= 1; i--) hist[i] = hist[i - 1];
  hist[0] = currentRunLen;
}

function finderCountPatterns(hist) {
  const n = hist[1];
  const core =
    n > 0 &&
    hist[2] === n &&
    hist[3] === n * 3 &&
    hist[4] === n &&
    hist[5] === n;
  return (core && hist[0] >= n * 4 && hist[6] >= n ? 1 : 0) +
         (core && hist[6] >= n * 4 && hist[0] >= n ? 1 : 0);
}

function finderTerminateAndCount(currentRunColor, currentRunLen, hist, size) {
  if (currentRunColor) {
    finderAddHistory(currentRunLen, hist);
    currentRunLen = 0;
  }
  currentRunLen += size;
  finderAddHistory(currentRunLen, hist);
  return finderCountPatterns(hist);
}

/**
 * Encode UTF-8 string into a QR matrix.
 * @param {string} text
 * @param {'L'|'M'|'Q'|'H'} ecName
 * @returns {{ version: number, size: number, modules: number[][] }}
 */
export function encodeQr(text, ecName = 'M') {
  const ec = EC_LEVEL[ecName] || EC_LEVEL.M;
  const bytes = new TextEncoder().encode(text);

  // Pick smallest version 1..10 that fits byte-mode payload
  let version = -1;
  for (let v = 1; v <= 10; v++) {
    const ccBits = v <= 9 ? 8 : 16;
    const neededBits = 4 + ccBits + bytes.length * 8;
    const capBits = getNumDataCodewords(v, ec.index) * 8;
    if (neededBits <= capBits) {
      version = v;
      break;
    }
  }
  if (version < 0) {
    throw new Error(`QR payload too long (${bytes.length} bytes) for versions 1..10`);
  }

  // Build data bit stream (Byte mode = 0b0100)
  const bitBuf = [];
  const ccBits = version <= 9 ? 8 : 16;
  appendBits(0b0100, 4, bitBuf);
  appendBits(bytes.length, ccBits, bitBuf);
  for (const b of bytes) appendBits(b, 8, bitBuf);

  const dataCapBits = getNumDataCodewords(version, ec.index) * 8;
  appendBits(0, Math.min(4, dataCapBits - bitBuf.length), bitBuf);
  appendBits(0, (8 - (bitBuf.length % 8)) % 8, bitBuf);
  for (let pad = 0xec; bitBuf.length < dataCapBits; pad ^= 0xec ^ 0x11) {
    appendBits(pad, 8, bitBuf);
  }

  const dataCodewords = new Uint8Array(dataCapBits / 8);
  for (let i = 0; i < bitBuf.length; i++) {
    dataCodewords[i >>> 3] |= bitBuf[i] << (7 - (i & 7));
  }

  const allCodewords = addEccAndInterleave(dataCodewords, version, ec.index);
  const size = version * 4 + 17;
  const modules = Array.from({ length: size }, () => new Uint8Array(size));
  const isFunc = Array.from({ length: size }, () => new Uint8Array(size));

  const setFunc = (x, y, dark) => {
    modules[y][x] = dark ? 1 : 0;
    isFunc[y][x] = 1;
  };

  // Timing patterns
  for (let i = 0; i < size; i++) {
    setFunc(6, i, i % 2 === 0);
    setFunc(i, 6, i % 2 === 0);
  }

  // Finder patterns + separators
  const drawFinder = (cx, cy) => {
    for (let dy = -4; dy <= 4; dy++) {
      for (let dx = -4; dx <= 4; dx++) {
        const xx = cx + dx;
        const yy = cy + dy;
        if (xx >= 0 && xx < size && yy >= 0 && yy < size) {
          const dist = Math.max(Math.abs(dx), Math.abs(dy));
          setFunc(xx, yy, dist !== 2 && dist !== 4);
        }
      }
    }
  };
  drawFinder(3, 3);
  drawFinder(size - 4, 3);
  drawFinder(3, size - 4);

  // Alignment patterns
  const alignPos = getAlignmentPatternPositions(version);
  for (let i = 0; i < alignPos.length; i++) {
    for (let j = 0; j < alignPos.length; j++) {
      if ((i === 0 && j === 0) || (i === 0 && j === alignPos.length - 1) || (i === alignPos.length - 1 && j === 0)) {
        continue;
      }
      const cx = alignPos[i];
      const cy = alignPos[j];
      for (let dy = -2; dy <= 2; dy++) {
        for (let dx = -2; dx <= 2; dx++) {
          setFunc(cx + dx, cy + dy, Math.max(Math.abs(dx), Math.abs(dy)) !== 1);
        }
      }
    }
  }

  // Format bits placeholder
  const drawFormatBits = (mask) => {
    const data = (ec.formatBits << 3) | mask;
    let rem = data;
    for (let i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >>> 9) * 0x537);
    const bits = ((data << 10) | rem) ^ 0x5412;

    for (let i = 0; i <= 5; i++) setFunc(8, i, ((bits >>> i) & 1) !== 0);
    setFunc(8, 7, ((bits >>> 6) & 1) !== 0);
    setFunc(8, 8, ((bits >>> 7) & 1) !== 0);
    setFunc(7, 8, ((bits >>> 8) & 1) !== 0);
    for (let i = 9; i < 15; i++) setFunc(14 - i, 8, ((bits >>> i) & 1) !== 0);

    for (let i = 0; i < 8; i++) setFunc(size - 1 - i, 8, ((bits >>> i) & 1) !== 0);
    for (let i = 8; i < 15; i++) setFunc(8, size - 15 + i, ((bits >>> i) & 1) !== 0);
    setFunc(8, size - 8, true); // Dark module
  };
  drawFormatBits(0);

  // Version bits (for version >= 7)
  if (version >= 7) {
    let rem = version;
    for (let i = 0; i < 12; i++) rem = (rem << 1) ^ ((rem >>> 11) * 0x1f25);
    const bits = (version << 12) | rem;
    for (let i = 0; i < 18; i++) {
      const bit = ((bits >>> i) & 1) !== 0;
      const a = size - 11 + (i % 3);
      const b = Math.floor(i / 3);
      setFunc(a, b, bit);
      setFunc(b, a, bit);
    }
  }

  // Zigzag place codewords
  let bitIdx = 0;
  for (let right = size - 1; right >= 1; right -= 2) {
    if (right === 6) right = 5;
    for (let vert = 0; vert < size; vert++) {
      for (let j = 0; j < 2; j++) {
        const x = right - j;
        const upward = ((right + 1) & 2) === 0;
        const y = upward ? size - 1 - vert : vert;
        if (!isFunc[y][x] && bitIdx < allCodewords.length * 8) {
          modules[y][x] = (allCodewords[bitIdx >>> 3] >>> (7 - (bitIdx & 7))) & 1;
          bitIdx++;
        }
      }
    }
  }

  const applyMask = (mask) => {
    for (let y = 0; y < size; y++) {
      for (let x = 0; x < size; x++) {
        if (isFunc[y][x]) continue;
        let invert = false;
        switch (mask) {
          case 0: invert = (x + y) % 2 === 0; break;
          case 1: invert = y % 2 === 0; break;
          case 2: invert = x % 3 === 0; break;
          case 3: invert = (x + y) % 3 === 0; break;
          case 4: invert = (Math.floor(x / 3) + Math.floor(y / 2)) % 2 === 0; break;
          case 5: invert = ((x * y) % 2) + ((x * y) % 3) === 0; break;
          case 6: invert = (((x * y) % 2) + ((x * y) % 3)) % 2 === 0; break;
          case 7: invert = (((x + y) % 2) + ((x * y) % 3)) % 2 === 0; break;
        }
        if (invert) modules[y][x] ^= 1;
      }
    }
  };

  // Pick optimal mask (0..7)
  let bestMask = 0;
  let minPenalty = Infinity;
  for (let m = 0; m < 8; m++) {
    applyMask(m);
    drawFormatBits(m);
    const p = computePenalty(modules, size);
    if (p < minPenalty) {
      minPenalty = p;
      bestMask = m;
    }
    applyMask(m);
  }
  applyMask(bestMask);
  drawFormatBits(bestMask);

  return {
    version,
    size,
    modules: modules.map((row) => Array.from(row)),
  };
}
