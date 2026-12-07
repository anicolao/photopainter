import { readFileSync } from 'node:fs';
import { describe, expect, it } from 'vitest';
import { dither, enhance } from '../src/dither.js';

const fx = JSON.parse(readFileSync(new URL('./fixtures/dither-133.json', import.meta.url), 'utf8'));

describe('dither (port of framephotos/tools/dither.py)', () => {
	it('matches the Python implementation pixel for pixel', () => {
		const ink = dither(Uint8Array.from(fx.rgb), fx.w, fx.h, 3);
		const same = ink.filter((k, i) => k === fx.ink[i]).length;
		expect(same / ink.length).toBe(1);
	});
	it('enhances like PIL (unsharp mask, contrast, colour) to within rounding', () => {
		const rgb = Uint8Array.from(fx.rgb);
		enhance(rgb, fx.w, fx.h);
		let total = 0, worst = 0;
		for (let i = 0; i < rgb.length; i++) {
			const d = Math.abs(rgb[i] - fx.enhanced[i]);
			total += d;
			worst = Math.max(worst, d);
		}
		expect(total / rgb.length).toBeLessThan(1.5);
		expect(worst).toBeLessThan(16);
	});
});
