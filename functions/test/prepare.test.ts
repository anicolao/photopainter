import { describe, expect, it } from 'vitest';
import { inflateSync } from 'node:zlib';
import { createCanvas } from '@napi-rs/canvas';
import { coverSize, cropRect, maxPng, preparePhoto, rotateCW } from '../src/prepare.js';
import { encodeIndexedPng, encodeSpectra6Png } from '../src/png.js';
import { PANELS } from '../src/dither.js';
import type { FrameConfig } from '../src/config.js';

function chunkData(png: Buffer, type: string): Buffer {
	const at = png.indexOf(type);
	return png.subarray(at + 4, at + 4 + png.readUInt32BE(at - 4));
}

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

describe('ACeP 7-colour frames', () => {
	it('encode orange as code 6 in the acep565 reference colours', () => {
		const png = encodeIndexedPng(Uint8Array.from([0, 1, 2, 3, 4, 5, 6, 1]), 4, 2, PANELS.acep7.reference);
		const plte = chunkData(png, 'PLTE');
		expect(plte.length).toBe(7 * 3);
		expect([...plte.subarray(4 * 3, 5 * 3)]).toEqual([200, 0, 0]); // code 4 = red on ACeP
		expect([...plte.subarray(6 * 3, 7 * 3)]).toEqual([230, 120, 0]); // code 6 = orange
		expect([...inflateSync(chunkData(png, 'IDAT'))]).toEqual([0, 0x01, 0x23, 0, 0x45, 0x61]);
	});
	it('size the PNG limit to the frame download buffer', () => {
		expect(maxPng({ width: 1200, height: 1600 })).toBe(974336); // 1200*1600/2 + 64 KB - 50 KB
		expect(maxPng({ width: 600, height: 448 })).toBe(462 * 1024);
	});
	it('prepare a photo as a 600x448 indexed PNG of ACeP codes', async () => {
		const c = createCanvas(800, 600);
		const ctx = c.getContext('2d');
		const g = ctx.createLinearGradient(0, 0, 800, 0);
		g.addColorStop(0, '#e67800');
		g.addColorStop(0.5, '#2060ff');
		g.addColorStop(1, '#ffffff');
		ctx.fillStyle = g;
		ctx.fillRect(0, 0, 800, 600);
		const jpeg = await c.encode('jpeg');
		const fakeFetch = (async () => new Response(jpeg)) as unknown as typeof fetch;
		const frame: FrameConfig = {
			name: 'test', width: 600, height: 448, panel: 'acep7', orientation: 'landscape', tz: 'America/Toronto',
			periodMs: 1, recent: 1, oldEvery: 100, dayStartHour: 7, dayEndHour: 22
		};
		const png = await preparePhoto({ id: 'x', url: 'https://example.invalid/p', width: 800, height: 600, taken: 0, added: 0, video: false }, frame, fakeFetch);
		expect([png.readUInt32BE(16), png.readUInt32BE(20), png[24], png[25]]).toEqual([600, 448, 4, 3]);
		const raw = inflateSync(chunkData(png, 'IDAT'));
		const seen = new Set<number>();
		for (let y = 0; y < 448; y++)
			for (let x = 0; x < 300; x++) {
				const b = raw[y * 301 + 1 + x];
				seen.add(b >> 4).add(b & 15);
			}
		expect(Math.max(...seen)).toBeLessThanOrEqual(6);
		expect(seen.has(6)).toBe(true); // the orange end uses orange ink
		expect(png.length).toBeLessThan(maxPng(frame));
	});
});
