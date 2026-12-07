/**
 * Read a Google Photos album through its share link.
 *
 * Google removed API access to albums an app didn't create (March 2025), so
 * this reads the album's share page the way a signed-out browser does: the
 * short link redirects to photos.google.com/share/<album>?key=<key>, whose page
 * embeds the first 300 items (`AF_initDataCallback` key ds:1) and a page
 * token; later pages come from the page's own data endpoint (RPC snAcKc).
 * It is not an API, so everything is validated and a change of layout throws
 * rather than returning something wrong.
 *
 * The link, the album page and the item URLs are all capabilities: anyone
 * holding them can see the photos. Never log them.
 */

export interface AlbumItem {
	id: string;
	/** lh3.googleusercontent.com base URL; append =wW-hH for a sized JPEG */
	url: string;
	width: number;
	height: number;
	taken: number; // ms since epoch
	added: number; // ms since epoch, when it was added to the album
	video: boolean;
}

const UA = 'curl/8'; // a non-browser agent gets a plain redirect from the short link
const VIDEO_KEY = '76647426';
const TIMEOUT_MS = 30000;

export class AlbumError extends Error {}

type Fetch = typeof fetch;

/** Resolve the share link to the album ID and key. */
async function resolve(link: string, f: Fetch): Promise<{ page: string; albumId: string; key: string }> {
	let url = link;
	for (let i = 0; i < 5; i++) {
		const u = new URL(url);
		if (u.hostname === 'photos.google.com' && u.pathname.startsWith('/share/')) {
			const albumId = u.pathname.split('/')[2];
			const key = u.searchParams.get('key');
			if (!albumId || !key) throw new AlbumError('share URL without album ID or key');
			return { page: url, albumId, key };
		}
		const r = await f(url, { redirect: 'manual', headers: { 'User-Agent': UA }, signal: AbortSignal.timeout(TIMEOUT_MS) });
		const loc = r.headers.get('location');
		if (r.status < 300 || r.status >= 400 || !loc) throw new AlbumError(`share link did not redirect (HTTP ${r.status})`);
		url = new URL(loc, url).toString();
	}
	throw new AlbumError('too many redirects');
}

/** One item from the page data; null for anything that isn't a well-formed item. */
export function parseItem(x: unknown): AlbumItem | null {
	if (!Array.isArray(x) || typeof x[0] !== 'string' || !Array.isArray(x[1])) return null;
	const [url, width, height] = x[1];
	if (typeof url !== 'string' || !url.startsWith('https://lh3.googleusercontent.com/')) return null;
	if (typeof width !== 'number' || typeof height !== 'number' || typeof x[2] !== 'number' || typeof x[5] !== 'number') return null;
	const meta = x[x.length - 1];
	const video = !!meta && typeof meta === 'object' && !Array.isArray(meta) && VIDEO_KEY in meta;
	return { id: x[0], url, width, height, taken: x[2], added: x[5], video };
}

function parsePage(data: unknown): { items: AlbumItem[]; next: string | null } {
	if (!Array.isArray(data) || !Array.isArray(data[1])) throw new AlbumError('unexpected album data');
	const items = data[1].map(parseItem);
	const good = items.filter((i): i is AlbumItem => i !== null);
	if (good.length < items.length) throw new AlbumError(`${items.length - good.length} of ${items.length} items unreadable`);
	const next = typeof data[2] === 'string' && data[2] ? data[2] : null;
	return { items: good, next };
}

export function parseSharePage(html: string): { items: AlbumItem[]; next: string | null } {
	const m = /AF_initDataCallback\(\{key: 'ds:1', hash: '\d+', data:([\s\S]*?), sideChannel: \{\}\}\);<\/script>/.exec(html);
	if (!m) throw new AlbumError('album data not found in the share page');
	return parsePage(JSON.parse(m[1]));
}

export function parseBatchResponse(body: string): { items: AlbumItem[]; next: string | null } {
	const line = body.split('\n').find((l) => l.startsWith('[["wrb.fr"'));
	if (!line) throw new AlbumError('no data in the album page response');
	const outer = JSON.parse(line);
	if (typeof outer?.[0]?.[2] !== 'string') throw new AlbumError('empty album page response');
	return parsePage(JSON.parse(outer[0][2]));
}

/** Every item in the album, in the album's order (newest taken first). */
export async function readAlbum(link: string, f: Fetch = fetch): Promise<AlbumItem[]> {
	const { page, albumId, key } = await resolve(link, f);
	const r = await f(page, { headers: { 'User-Agent': UA, 'Accept-Language': 'en' }, signal: AbortSignal.timeout(TIMEOUT_MS) });
	if (!r.ok) throw new AlbumError(`share page HTTP ${r.status}`);
	let { items, next } = parseSharePage(await r.text());
	for (let pages = 0; next; pages++) {
		if (pages > 200) throw new AlbumError('too many pages');
		const freq = JSON.stringify([[['snAcKc', JSON.stringify([albumId, next, null, key]), null, 'generic']]]);
		const b = await f('https://photos.google.com/_/PhotosUi/data/batchexecute', {
			method: 'POST',
			headers: { 'Content-Type': 'application/x-www-form-urlencoded;charset=UTF-8', 'User-Agent': UA },
			body: new URLSearchParams({ 'f.req': freq }).toString(),
			signal: AbortSignal.timeout(TIMEOUT_MS)
		});
		if (!b.ok) throw new AlbumError(`album page HTTP ${b.status}`);
		const p = parseBatchResponse(await b.text());
		items = items.concat(p.items);
		next = p.next;
	}
	const ids = new Set(items.map((i) => i.id));
	if (ids.size !== items.length) throw new AlbumError('duplicate items across pages');
	return items;
}
