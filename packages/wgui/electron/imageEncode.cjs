const path = require("path");

const SUPPORTED_EXTENSIONS = new Set([".png", ".jpg", ".jpeg", ".bmp", ".tga"]);

function validatePixelInput(bgra, width, height) {
  if (!Number.isInteger(width) || width <= 0 || !Number.isInteger(height) || height <= 0) {
    throw new Error(`Invalid captured image dimensions: ${width}x${height}`);
  }
  const expected = width * height * 4;
  if (!bgra || bgra.length < expected) {
    throw new Error(`Captured bitmap buffer too small: got ${bgra?.length ?? 0}, expected ${expected}`);
  }
}

// 32-bit uncompressed BGRA BMP with positive height (bottom-up scanlines).
function encodeBmp(bgra, width, height) {
  validatePixelInput(bgra, width, height);
  const stride = width * 4;
  const pixelBytes = stride * height;
  const headerSize = 54;
  const out = Buffer.allocUnsafe(headerSize + pixelBytes);

  out.write("BM", 0, 2, "ascii");
  out.writeUInt32LE(headerSize + pixelBytes, 2);
  out.writeUInt32LE(0, 6);
  out.writeUInt32LE(headerSize, 10);

  out.writeUInt32LE(40, 14);
  out.writeInt32LE(width, 18);
  out.writeInt32LE(height, 22);
  out.writeUInt16LE(1, 26);
  out.writeUInt16LE(32, 28);
  out.writeUInt32LE(0, 30);
  out.writeUInt32LE(pixelBytes, 34);
  out.writeInt32LE(0, 38);
  out.writeInt32LE(0, 42);
  out.writeUInt32LE(0, 46);
  out.writeUInt32LE(0, 50);

  for (let y = 0; y < height; ++y) {
    const srcStart = (height - 1 - y) * stride;
    const dstStart = headerSize + y * stride;
    Buffer.from(bgra.buffer, bgra.byteOffset + srcStart, stride).copy(out, dstStart);
  }
  return out;
}

// 32-bit uncompressed true-color TGA in top-left origin order (descriptor bit 0x20 + 8 alpha bits = 0x28).
function encodeTga(bgra, width, height) {
  validatePixelInput(bgra, width, height);
  if (width > 0xffff || height > 0xffff) {
    throw new Error(`TGA dimensions exceed 65535: ${width}x${height}`);
  }
  const pixelBytes = width * height * 4;
  const headerSize = 18;
  const out = Buffer.alloc(headerSize + pixelBytes);
  out[2] = 2;
  out.writeUInt16LE(width, 12);
  out.writeUInt16LE(height, 14);
  out[16] = 32;
  out[17] = 0x28;
  Buffer.from(bgra.buffer, bgra.byteOffset, pixelBytes).copy(out, headerSize);
  return out;
}

function encodeNativeImage(image, filePath, jpegQuality = 92) {
  if (!image || image.isEmpty()) throw new Error("Captured image is empty");
  const ext = path.extname(filePath).toLowerCase();
  if (!SUPPORTED_EXTENSIONS.has(ext)) {
    throw new Error(`Unsupported image extension '${ext}'; supported formats: .png, .jpg, .jpeg, .bmp, .tga`);
  }
  const { width, height } = image.getSize();
  if (width <= 0 || height <= 0) throw new Error("Captured image has zero size");

  let buffer;
  if (ext === ".png") buffer = image.toPNG();
  else if (ext === ".jpg" || ext === ".jpeg") buffer = image.toJPEG(jpegQuality);
  else if (ext === ".bmp") buffer = encodeBmp(image.toBitmap(), width, height);
  else buffer = encodeTga(image.toBitmap(), width, height);

  return { buffer, width, height };
}

module.exports = { SUPPORTED_EXTENSIONS, encodeBmp, encodeTga, encodeNativeImage };
