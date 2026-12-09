/**
 * Private photos for e-ink frames, from a Google Photos album's share link.
 * See docs/GOOGLE_PHOTOS_DESIGN.md.
 *
 *   syncAlbum  every 15 min: read the album, keep its manifest in a private bucket
 *   photo      GET with "Authorization: Bearer <frame's Firebase ID token>":
 *              the frame's current photo as a panel-ready PNG
 *
 * Deployed to the hm-anicolao project (which has billing for functions); the
 * frames' identities live in photopainter-anicolao and their ID tokens are
 * verified against that project. Nothing here logs the album link, photo
 * URLs, item IDs or image data: only counts and hashed IDs.
 */
import { createHash } from 'node:crypto';
import { initializeApp } from 'firebase-admin/app';
import { getAuth } from 'firebase-admin/auth';
import { getStorage } from 'firebase-admin/storage';
import { onRequest } from 'firebase-functions/https';
import * as logger from 'firebase-functions/logger';
import { defineSecret } from 'firebase-functions/params';
import { onSchedule } from 'firebase-functions/scheduler';
import { readAlbum, type AlbumItem } from './album.js';
import { BUCKET_LOCATION, BUCKET_SUFFIX, FRAMES, PHOTOS_PROJECT, PREP_VERSION } from './config.js';
import { FetchError, maxPng, preparePhoto } from './prepare.js';
import { choose, type RotationState } from './select.js';

const ALBUM_URL = defineSecret('GPHOTOS_ALBUM_URL');

initializeApp();
const framesAuth = getAuth(initializeApp({ projectId: PHOTOS_PROJECT }, 'frames'));

interface Manifest {
	v: 1;
	syncedAt: number;
	items: AlbumItem[];
}

const hashId = (id: string) => createHash('sha256').update(id).digest('hex').slice(0, 16);
const scrub = (e: unknown) => String(e instanceof Error ? e.message : e).replace(/https?:\/\/\S+/g, '<url>');

let bucketReady: Promise<void> | null = null;
function bucket() {
	const b = getStorage().bucket(`${process.env.GCLOUD_PROJECT}${BUCKET_SUFFIX}`);
	bucketReady ??= (async () => {
		const [exists] = await b.exists();
		if (!exists) {
			await b.create({
				location: BUCKET_LOCATION,
				iamConfiguration: { uniformBucketLevelAccess: { enabled: true }, publicAccessPrevention: 'enforced' }
			});
			logger.info('created private bucket');
		}
	})().catch((e) => {
		bucketReady = null;
		throw e;
	});
	return bucketReady.then(() => b);
}

async function readJson<T>(path: string): Promise<T | null> {
	const f = (await bucket()).file(path);
	try {
		const [buf] = await f.download();
		return JSON.parse(buf.toString()) as T;
	} catch (e) {
		if ((e as { code?: number }).code === 404) return null;
		throw e;
	}
}

async function writeJson(path: string, v: unknown) {
	await (await bucket()).file(path).save(JSON.stringify(v), { contentType: 'application/json', resumable: false });
}

const pngPath = (frameId: string, id: string) => `png/${frameId}/${hashId(id)}-v${PREP_VERSION}.png`;

/** Read the album, store its manifest, and drop prepared images of photos no longer in it. */
async function sync(link: string): Promise<Manifest> {
	const items = await readAlbum(link);
	const m: Manifest = { v: 1, syncedAt: Date.now(), items };
	await writeJson('manifest.json', m);
	const keep = new Set<string>();
	for (const fid of Object.keys(FRAMES)) for (const i of items) keep.add(pngPath(fid, i.id));
	const [files] = await (await bucket()).getFiles({ prefix: 'png/' });
	const stale = files.filter((f) => !keep.has(f.name));
	await Promise.all(stale.map((f) => f.delete({ ignoreNotFound: true })));
	logger.info('album synced', { items: items.length, videos: items.filter((i) => i.video).length, removedImages: stale.length });
	return m;
}

/**
 * Prepare, ahead of the frame's request, the photo it should show now and the
 * one after, plus any new photos: downloading and dithering can take longer
 * than the frame waits for a response.
 */
async function warm(frameId: string, m: Manifest, link: string) {
	const frame = FRAMES[frameId];
	const state = await readJson<RotationState>(`state/${frameId}.json`);
	const now = Date.now();
	const c = choose(state, m.items, now, frame);
	if (!c) return;
	const upcoming = [c.item];
	const after = choose(c.state, m.items, c.next, frame);
	if (after) upcoming.push(after.item);
	upcoming.push(...m.items.filter((i) => !i.video && state && !(i.id in state.shown)).slice(0, 4));
	const b = await bucket();
	for (const item of new Set(upcoming)) {
		const [cached] = await b.file(pngPath(frameId, item.id)).exists();
		if (!cached) await photoPng(frameId, item, link);
	}
}

export const syncAlbum = onSchedule(
	{ schedule: 'every 15 minutes', region: 'us-central1', secrets: [ALBUM_URL], timeoutSeconds: 540, memory: '1GiB', retryCount: 0 },
	async () => {
		const link = ALBUM_URL.value();
		let m: Manifest;
		try {
			m = await sync(link);
		} catch (e) {
			logger.error('album sync failed; frames keep their current photos', { error: scrub(e) });
			return;
		}
		for (const frameId of Object.keys(FRAMES)) {
			try {
				await warm(frameId, m, link);
			} catch (e) {
				logger.error('preparing upcoming photos failed', { frame: frameId, error: scrub(e) });
			}
		}
	}
);

/** The frame's prepared PNG for item, made and cached on first use. */
async function photoPng(frameId: string, item: AlbumItem, link: string): Promise<Buffer | null> {
	const f = (await bucket()).file(pngPath(frameId, item.id));
	try {
		return (await f.download())[0];
	} catch (e) {
		if ((e as { code?: number }).code !== 404) throw e;
	}
	let png: Buffer;
	try {
		png = await preparePhoto(item, FRAMES[frameId]);
	} catch (e) {
		if (!(e instanceof FetchError)) throw e;
		// photo URLs may expire: read the album again and retry with a fresh one
		const fresh = (await sync(link)).items.find((i) => i.id === item.id);
		if (!fresh) return null;
		png = await preparePhoto(fresh, FRAMES[frameId]);
	}
	if (png.length > maxPng(FRAMES[frameId])) {
		logger.warn('prepared photo too large for the frame', { item: hashId(item.id), bytes: png.length });
		return null;
	}
	await f.save(png, { contentType: 'image/png', resumable: false });
	logger.info('prepared photo', { frame: frameId, item: hashId(item.id), bytes: png.length });
	return png;
}

export const photo = onRequest(
	{ region: 'us-central1', secrets: [ALBUM_URL], memory: '1GiB', timeoutSeconds: 120, maxInstances: 2, concurrency: 1 },
	async (req, res) => {
		res.set('Cache-Control', 'private, no-store');
		if (req.method !== 'GET') {
			res.status(405).end();
			return;
		}
		const m = /^Bearer (\S+)$/.exec(req.get('authorization') ?? '');
		let frameId: string;
		try {
			if (!m) throw new Error('no token');
			frameId = (await framesAuth.verifyIdToken(m[1])).uid;
		} catch {
			res.status(401).end();
			return;
		}
		const frame = FRAMES[frameId];
		if (!frame) {
			logger.warn('photo requested by a frame not on the list', { frame: frameId });
			res.status(403).end();
			return;
		}
		try {
			const link = ALBUM_URL.value();
			const manifest = (await readJson<Manifest>('manifest.json')) ?? (await sync(link));
			const statePath = `state/${frameId}.json`;
			const prev = await readJson<RotationState>(statePath);
			const now = Date.now();
			let choice = choose(prev, manifest.items, now, frame);
			if (!choice) {
				res.status(503).set('X-Next-Wake-In', '900').end();
				return;
			}
			const etagOf = (c: { item: AlbumItem }) => `"${hashId(c.item.id)}-${PREP_VERSION}"`;
			const headers = (c: { next: number }) => {
				res.set('X-Next-Wake-In', String(Math.round((c.next - now) / 1000)));
				res.set('Access-Control-Expose-Headers', 'ETag, X-Next-Wake-In');
			};
			if (!choice.changed && req.get('if-none-match') === etagOf(choice)) {
				if (!prev) await writeJson(statePath, choice.state);
				res.set('ETag', etagOf(choice));
				headers(choice);
				res.status(304).end();
				return;
			}
			let png = await photoPng(frameId, choice.item, link);
			if (!png) {
				// gone from the album or unusable: move on to another photo
				const items = manifest.items.filter((i) => i.id !== choice!.item.id);
				choice = choose({ ...choice.state, current: null }, items, now, frame);
				png = choice && (await photoPng(frameId, choice.item, link));
				if (!choice || !png) throw new Error('no usable photo');
			}
			if (choice.changed || !prev) {
				await writeJson(statePath, choice.state);
				logger.info('photo changed', { frame: frameId, item: hashId(choice.item.id), kind: choice.state.kind, slot: choice.state.slot });
			}
			res.set('ETag', etagOf(choice));
			headers(choice);
			res.status(200).type('image/png').send(png);
		} catch (e) {
			logger.error('photo failed', { frame: frameId, error: scrub(e) });
			res.status(500).set('X-Next-Wake-In', '900').end();
		}
	}
);
