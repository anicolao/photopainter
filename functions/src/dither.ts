/**
 * Photo -> panel ink indices (Spectra 6, or ACeP 7-colour), ported from framephotos/tools/dither.py
 * (the defaults chosen there by eye on both panels, December 2026):
 * unsharp mask, contrast 1.1, saturation 1.5, then Floyd-Steinberg in
 * gamma-encoded values against the panel's measured inks, midtones lifted
 * (gamma 0.72), the photo's white aimed at a neutral grey as bright as the
 * panel's white, balanced colour weights, and error clamped to the inks' range.
 */

type RGB = [number, number, number];

export const INKS = ['black', 'white', 'yellow', 'red', 'blue', 'green'] as const;
/** sRGB of each ink, measured from 200 dpi scans of the 13.3" panel; order as INKS */
export const MEASURED_133: RGB[] = [
	[17, 7, 43], [141, 157, 147], [168, 165, 24], [90, 6, 47], [28, 53, 114], [51, 69, 62]
];
/** the panel's own colour code for each ink (code 4 is unused) */
export const NATIVE_CODE = [0, 1, 2, 3, 5, 6];
/** reference colours the firmware maps exactly, by native code */
export const REFERENCE: Record<number, RGB> = {
	0: [0, 0, 0], 1: [255, 255, 255], 2: [255, 230, 0], 3: [200, 0, 0], 5: [0, 40, 200], 6: [0, 140, 40]
};

/** A panel's inks: what they look like, and how the firmware names them. */
export interface Panel {
	/** sRGB of each ink, as it appears on the panel (black first, white second) */
	measured: RGB[];
	/** the panel's colour code for each ink, order as measured */
	code: number[];
	/** reference colour per code: the PNG palette, which the firmware maps exactly */
	reference: Record<number, RGB>;
}

export const PANELS: Record<'spectra6' | 'acep7', Panel> = {
	// Spectra 6 (13.3" and 7.3"): inks as INKS
	spectra6: { measured: MEASURED_133, code: NATIVE_CODE, reference: REFERENCE },
	// ACeP 7-colour (Waveshare 5.65" (F)): black, white, green, blue, red,
	// yellow, orange = codes 0..6. Appearance from Pimoroni's "saturated"
	// palette for this panel (Inky Impression 5.7") until it is scanned like
	// the 13.3"; reference colours as hm's acep565 target and the firmware.
	acep7: {
		measured: [[57, 48, 57], [255, 255, 255], [58, 91, 70], [61, 59, 94], [156, 72, 75], [208, 190, 71], [177, 106, 73]],
		code: [0, 1, 2, 3, 4, 5, 6],
		reference: {
			0: [0, 0, 0], 1: [255, 255, 255], 2: [0, 140, 40], 3: [0, 40, 200], 4: [200, 0, 0], 5: [255, 230, 0], 6: [230, 120, 0]
		}
	}
};

export interface DitherOptions {
	measured: RGB[];
	gamma: number;
	neutral: number;
	weights: [number, number, number];
}

export const DEFAULTS: DitherOptions = { measured: MEASURED_133, gamma: 0.72, neutral: 1.0, weights: [0.3, 0.4, 0.3] };

/** Floyd-Steinberg on RGB(A) pixels; returns ink indices (order as INKS), row-major. */
export function dither(rgba: Uint8Array | Uint8ClampedArray, w: number, h: number, channels: 3 | 4, o: DitherOptions = DEFAULTS): Uint8Array {
	const inks = o.measured.map((c) => c.map((v) => v / 255));
	const black = inks[0];
	let white = inks[1];
	if (o.neutral) {
		const mean = (white[0] + white[1] + white[2]) / 3;
		white = white.map((v) => v + o.neutral * (mean - v));
	}
	const lo = [0, 1, 2].map((c) => Math.min(...inks.map((k) => k[c])));
	const hi = [0, 1, 2].map((c) => Math.max(...inks.map((k) => k[c])));
	const a = new Float64Array(w * h * 3);
	for (let i = 0; i < w * h; i++) {
		for (let c = 0; c < 3; c++) {
			let v = rgba[i * channels + c] / 255;
			if (o.gamma !== 1) v = v ** o.gamma;
			a[i * 3 + c] = black[c] + (white[c] - black[c]) * v; // photo range -> panel range
		}
	}
	const [w0, w1, w2] = o.weights;
	const out = new Uint8Array(w * h);
	const spread = (j: number, e0: number, e1: number, e2: number, f: number) => {
		a[j] += e0 * f;
		a[j + 1] += e1 * f;
		a[j + 2] += e2 * f;
	};
	for (let y = 0; y < h; y++) {
		for (let x = 0; x < w; x++) {
			const i = (y * w + x) * 3;
			// keep accumulated error inside what the inks can reach, or colours
			// outside the panel's gamut pile it up into blotches
			const p0 = Math.min(Math.max(a[i], lo[0]), hi[0]);
			const p1 = Math.min(Math.max(a[i + 1], lo[1]), hi[1]);
			const p2 = Math.min(Math.max(a[i + 2], lo[2]), hi[2]);
			let best = 0, bestD = Infinity;
			for (let k = 0; k < inks.length; k++) {
				const d0 = inks[k][0] - p0, d1 = inks[k][1] - p1, d2 = inks[k][2] - p2;
				const d = d0 * d0 * w0 + d1 * d1 * w1 + d2 * d2 * w2;
				if (d < bestD) { bestD = d; best = k; }
			}
			out[y * w + x] = best;
			const e0 = p0 - inks[best][0], e1 = p1 - inks[best][1], e2 = p2 - inks[best][2];
			if (x + 1 < w) spread(i + 3, e0, e1, e2, 7 / 16);
			if (y + 1 < h) {
				const n = i + w * 3;
				if (x > 0) spread(n - 3, e0, e1, e2, 3 / 16);
				spread(n, e0, e1, e2, 5 / 16);
				if (x + 1 < w) spread(n + 3, e0, e1, e2, 1 / 16);
			}
		}
	}
	return out;
}

const clip8 = (v: number) => (v < 0 ? 0 : v > 255 ? 255 : Math.round(v));
const luma = (r: number, g: number, b: number) => (r * 19595 + g * 38470 + b * 7471 + 0x8000) >> 16; // PIL's L

/** Separable Gaussian blur of an RGB buffer (sigma in pixels), edges clamped. */
function blur(src: Uint8Array, w: number, h: number, sigma: number): Float32Array {
	const r = Math.ceil(sigma * 3);
	const k = new Float32Array(2 * r + 1);
	let sum = 0;
	for (let i = -r; i <= r; i++) sum += k[i + r] = Math.exp(-(i * i) / (2 * sigma * sigma));
	for (let i = 0; i < k.length; i++) k[i] /= sum;
	const tmp = new Float32Array(w * h * 3), out = new Float32Array(w * h * 3);
	for (let y = 0; y < h; y++)
		for (let x = 0; x < w; x++)
			for (let c = 0; c < 3; c++) {
				let s = 0;
				for (let i = -r; i <= r; i++) s += k[i + r] * src[(y * w + Math.min(w - 1, Math.max(0, x + i))) * 3 + c];
				tmp[(y * w + x) * 3 + c] = s;
			}
	for (let y = 0; y < h; y++)
		for (let x = 0; x < w; x++)
			for (let c = 0; c < 3; c++) {
				let s = 0;
				for (let i = -r; i <= r; i++) s += k[i + r] * tmp[(Math.min(h - 1, Math.max(0, y + i)) * w + x) * 3 + c];
				out[(y * w + x) * 3 + c] = s;
			}
	return out;
}

/** As dither.py before dithering: UnsharpMask(1.2, 40, 2), Contrast(1.1), Color(1.5). In place on RGB. */
export function enhance(rgb: Uint8Array, w: number, h: number, contrast = 1.1, saturation = 1.5): void {
	const b = blur(rgb, w, h, 1.2);
	for (let i = 0; i < rgb.length; i++) {
		const d = rgb[i] - b[i];
		if (Math.abs(d) >= 2) rgb[i] = clip8(rgb[i] + d * 0.4);
	}
	let total = 0;
	for (let i = 0; i < w * h; i++) total += luma(rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]);
	const mean = Math.floor(total / (w * h) + 0.5);
	for (let i = 0; i < rgb.length; i++) rgb[i] = clip8(mean + (rgb[i] - mean) * contrast);
	for (let i = 0; i < w * h; i++) {
		const l = luma(rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]);
		for (let c = 0; c < 3; c++) rgb[i * 3 + c] = clip8(l + (rgb[i * 3 + c] - l) * saturation);
	}
}
