import { createCanvas, loadImage } from '@napi-rs/canvas';
import type { AlbumItem } from './album.js';
import type { FrameConfig } from './config.js';
import { DEFAULTS, dither, enhance, PANELS } from './dither.js';
import { encodeIndexedPng } from './png.js';

/**
 * Largest PNG to send a frame: its download buffer is the larger of
 * w*h/2 + 64 KB and 512 KB (firmware content.c), less some margin.
 */
export function maxPng(frame: Pick<FrameConfig, 'width' | 'height'>): number {
	return Math.max((frame.width * frame.height) / 2 + 64 * 1024, 512 * 1024) - 50 * 1024;
}

export class FetchError extends Error {
	constructor(public status: number) {
		super(`photo fetch HTTP ${status}`);
	}
}

/** Size to ask Google for so the photo covers W x H (it fits within the box, keeping aspect). */
export function coverSize(w: number, h: number, W: number, H: number): [number, number] {
	const s = Math.max(W / w, H / h);
	return [Math.ceil(w * s), Math.ceil(h * s)];
}

/**
 * Crop rectangle (in source pixels) filling W x H. Sideways excess is cut
 * evenly; vertical excess mostly from the bottom (40% above, 60% below the
 * kept band), since faces sit high in most photos.
 */
export function cropRect(iw: number, ih: number, W: number, H: number): [number, number, number, number] {
	if (iw / ih > W / H) {
		const sw = (ih * W) / H;
		return [(iw - sw) / 2, 0, sw, ih];
	}
	const sh = (iw * H) / W;
	return [0, (ih - sh) * 0.4, iw, sh];
}

/** Rotate a row-major buffer 90 degrees clockwise (w x h -> h x w). */
export function rotateCW(src: Uint8Array, w: number, h: number): Uint8Array {
	const out = new Uint8Array(src.length);
	for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) out[x * h + (h - 1 - y)] = src[y * w + x];
	return out;
}

/** Fetch the photo, fill the frame (cropping for full bleed), dither, and encode for the panel. */
export async function preparePhoto(item: AlbumItem, frame: FrameConfig, f: typeof fetch = fetch): Promise<Buffer> {
	const nativePortrait = frame.height > frame.width;
	const rotate = (frame.orientation === 'portrait') !== nativePortrait;
	const W = rotate ? frame.height : frame.width; // as viewed
	const H = rotate ? frame.width : frame.height;
	const [rw, rh] = coverSize(item.width, item.height, W, H);
	const r = await f(`${item.url}=w${rw}-h${rh}`, { headers: { 'User-Agent': 'curl/8' }, signal: AbortSignal.timeout(30000) });
	if (!r.ok) throw new FetchError(r.status);
	const img = await loadImage(Buffer.from(await r.arrayBuffer()));
	const canvas = createCanvas(W, H);
	const ctx = canvas.getContext('2d');
	ctx.imageSmoothingEnabled = true;
	ctx.imageSmoothingQuality = 'high';
	const [sx, sy, sw, sh] = cropRect(img.width, img.height, W, H);
	ctx.drawImage(img, sx, sy, sw, sh, 0, 0, W, H);
	const rgba = ctx.getImageData(0, 0, W, H).data;
	const rgb = new Uint8Array(W * H * 3);
	for (let i = 0; i < W * H; i++) {
		rgb[i * 3] = rgba[i * 4];
		rgb[i * 3 + 1] = rgba[i * 4 + 1];
		rgb[i * 3 + 2] = rgba[i * 4 + 2];
	}
	enhance(rgb, W, H);
	const panel = PANELS[frame.panel];
	const ink = dither(rgb, W, H, 3, { ...DEFAULTS, measured: panel.measured });
	let codes: Uint8Array = ink.map((k) => panel.code[k]);
	if (rotate) codes = rotateCW(codes, W, H);
	return encodeIndexedPng(codes, frame.width, frame.height, panel.reference);
}
