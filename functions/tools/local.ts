// Try the pipeline locally without deploying:
//   GPHOTOS_ALBUM_URL=... npx tsx tools/local.ts OUT_DIR [count]
// Reads the album, prints counts (never URLs or IDs), and writes the first
// photos the frame would show as panel PNGs plus previews in the measured inks.
// OUT_DIR should be private scratch space: the images are the family's photos.
import { createCanvas } from '@napi-rs/canvas';
import { createHash } from 'node:crypto';
import { writeFileSync } from 'node:fs';
import { inflateSync } from 'node:zlib';
import { readAlbum } from '../src/album.js';
import { FRAMES } from '../src/config.js';
import { MEASURED_133, NATIVE_CODE } from '../src/dither.js';
import { preparePhoto } from '../src/prepare.js';
import { choose } from '../src/select.js';

const [out, count = '1'] = process.argv.slice(2);
const link = process.env.GPHOTOS_ALBUM_URL;
if (!out || !link) throw new Error('usage: GPHOTOS_ALBUM_URL=... tsx tools/local.ts OUT_DIR [count]');
const frame = Object.values(FRAMES)[0];
let t0 = Date.now();
const items = await readAlbum(link);
console.log(`album: ${items.length} items, ${items.filter((i) => i.video).length} videos, read in ${Date.now() - t0} ms`);
let state = null;
let now = Date.now();
for (let n = 0; n < Number(count); n++) {
	const c = choose(state, items, now, frame)!;
	state = c.state;
	now = c.next; // step to the next scheduled change
	t0 = Date.now();
	const png = await preparePhoto(c.item, frame);
	console.log(`#${n}: ${createHash('sha256').update(c.item.id).digest('hex').slice(0, 8)} ${c.changed ? 'new pick' : 'same'} ${c.state.kind}, ${c.item.width}x${c.item.height}, taken ${new Date(c.item.taken).toISOString().slice(0, 10)}, until ${new Date(c.next).toISOString().slice(5, 16)}, png ${png.length} bytes in ${Date.now() - t0} ms`);
	writeFileSync(`${out}/photo${n}.png`, png);
	// preview: decode our own PNG (4-bit, filter 0) and paint the measured inks
	const idat = png.indexOf('IDAT');
	const raw = inflateSync(png.subarray(idat + 4, idat + 4 + png.readUInt32BE(idat - 4)));
	const { width: W, height: H } = frame;
	const cv = createCanvas(W, H);
	const ctx = cv.getContext('2d');
	const img = ctx.createImageData(W, H);
	for (let y = 0; y < H; y++)
		for (let x = 0; x < W; x++) {
			const b = raw[y * (W / 2 + 1) + 1 + (x >> 1)];
			const code = x & 1 ? b & 15 : b >> 4;
			const rgb = MEASURED_133[NATIVE_CODE.indexOf(code)];
			img.data.set([...rgb, 255], (y * W + x) * 4);
		}
	ctx.putImageData(img, 0, 0);
	writeFileSync(`${out}/preview${n}.png`, cv.toBuffer('image/png'));
}
