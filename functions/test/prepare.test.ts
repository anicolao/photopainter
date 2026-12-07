import { describe, expect, it } from 'vitest';
import { inflateSync } from 'node:zlib';
import { coverSize, cropRect, rotateCW } from '../src/prepare.js';
import { encodeSpectra6Png } from '../src/png.js';

describe('framing', () => {
	it('asks Google for a size that covers the frame', () => {
		expect(coverSize(4032, 3024, 1200, 1600)).toEqual([2134, 1600]); // landscape photo on a portrait frame
		expect(coverSize(3024, 4032, 1200, 1600)).toEqual([1200, 1600]);
	});
	it('crops sideways excess evenly and vertical excess mostly from the bottom', () => {
		expect(cropRect(2134, 1600, 1200, 1600)).toEqual([467, 0, 1200, 1600]);
		const [x, y, w, h] = cropRect(1200, 2133, 1200, 1600);
		expect([x, w, h]).toEqual([0, 1200, 1600]);
		expect(y).toBeCloseTo(213.2);
	});
	it('rotates clockwise', () => {
		expect([...rotateCW(Uint8Array.from([1, 2, 3, 4, 5, 6]), 3, 2)]).toEqual([4, 1, 5, 2, 6, 3]);
	});
});

describe('png', () => {
	it('is a 4-bit indexed image of native codes in the reference palette, with no metadata', () => {
		const png = encodeSpectra6Png(Uint8Array.from([0, 1, 2, 3, 5, 6]), 3, 2);
		expect([png.readUInt32BE(16), png.readUInt32BE(20), png[24], png[25]]).toEqual([3, 2, 4, 3]);
		const chunks: string[] = [];
		for (let o = 8; o < png.length; ) {
			const len = png.readUInt32BE(o);
			chunks.push(png.toString('ascii', o + 4, o + 8));
			o += 12 + len;
		}
		expect(chunks).toEqual(['IHDR', 'PLTE', 'IDAT', 'IEND']);
		const idat = png.indexOf('IDAT');
		const raw = inflateSync(png.subarray(idat + 4, idat + 4 + png.readUInt32BE(idat - 4)));
		expect([...raw]).toEqual([0, 0x01, 0x20, 0, 0x35, 0x60]);
		const plte = png.indexOf('PLTE');
		expect([...png.subarray(plte + 4 + 5 * 3, plte + 4 + 6 * 3)]).toEqual([0, 40, 200]); // code 5 = blue
	});
});
