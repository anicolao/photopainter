import { crc32, deflateSync } from 'node:zlib';
import { REFERENCE } from './dither.js';

// After hm/functions/src/encode.ts.

function chunk(type: string, data: Buffer): Buffer {
	const len = Buffer.alloc(4);
	len.writeUInt32BE(data.length);
	const td = Buffer.concat([Buffer.from(type, 'ascii'), data]);
	const crc = Buffer.alloc(4);
	crc.writeUInt32BE(crc32(td) >>> 0);
	return Buffer.concat([len, td, crc]);
}

/**
 * 4-bit indexed PNG whose palette entry N is the panel's colour code N in the
 * firmware's reference colours (`reference`), so a decoder's index is the panel
 * colour; unused codes are white. No metadata chunks: the image carries
 * nothing but pixels.
 */
export function encodeIndexedPng(codes: Uint8Array, w: number, h: number, reference: Record<number, [number, number, number]>): Buffer {
	const n = Math.max(...Object.keys(reference).map(Number)) + 1;
	const plte = Buffer.alloc(n * 3, 255);
	for (const [code, rgb] of Object.entries(reference)) plte.set(rgb, Number(code) * 3);
	const stride = Math.ceil(w / 2);
	const raw = Buffer.alloc((stride + 1) * h);
	for (let y = 0; y < h; y++) {
		const row = y * (stride + 1); // filter byte 0: none
		for (let x = 0; x < w; x++) raw[row + 1 + (x >> 1)] |= (codes[y * w + x] & 15) << (x & 1 ? 0 : 4);
	}
	const ihdr = Buffer.alloc(13);
	ihdr.writeUInt32BE(w, 0);
	ihdr.writeUInt32BE(h, 4);
	ihdr[8] = 4; // bit depth
	ihdr[9] = 3; // indexed
	return Buffer.concat([
		Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
		chunk('IHDR', ihdr),
		chunk('PLTE', plte),
		chunk('IDAT', deflateSync(raw, { level: 9 })),
		chunk('IEND', Buffer.alloc(0))
	]);
}

/** Spectra 6 (code 4 unused). */
export function encodeSpectra6Png(codes: Uint8Array, w: number, h: number): Buffer {
	return encodeIndexedPng(codes, w, h, REFERENCE);
}
