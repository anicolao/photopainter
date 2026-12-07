import { describe, expect, it } from 'vitest';
import { parseBatchResponse, parseItem, parseSharePage, readAlbum } from '../src/album.js';

// Synthetic items in the share page's layout (no real album data in tests)
const item = (id: string, opts: { video?: boolean; w?: number; h?: number; taken?: number; added?: number } = {}) => [
	id,
	[`https://lh3.googleusercontent.com/pw/${id}`, opts.w ?? 3024, opts.h ?? 4032, null, null, null, null, null, [null, null, 14], [1234], null, [[null, null, 1, 1]]],
	opts.taken ?? 1794429114195,
	'abc',
	-18000000,
	opts.added ?? 1794453192330,
	['def'],
	[[2], [31, 0, 1]],
	2,
	opts.video ? { 15: 1, 76647426: [1, null, 720, 1280], 101428965: [0, 'x'] } : { 15: 1, 101428965: [0, 'x'] }
];
const page = (items: unknown[], next: string | null) =>
	`<html><script>AF_initDataCallback({key: 'ds:0', hash: '1', data:[], sideChannel: {}});</script>` +
	`<script>AF_initDataCallback({key: 'ds:1', hash: '2', data:${JSON.stringify([null, items, next, ['meta']])}, sideChannel: {}});</script></html>`;
const batch = (items: unknown[], next: string | null) =>
	`)]}'\n\n123\n${JSON.stringify([['wrb.fr', 'snAcKc', JSON.stringify([null, items, next]), null, null, null, 'generic']])}\n25\n[["e",4]]\n`;

describe('album share page', () => {
	it('reads photos and marks videos', () => {
		const { items, next } = parseSharePage(page([item('a'), item('b', { video: true })], 'tok'));
		expect(items.map((i) => [i.id, i.video, i.width, i.height])).toEqual([['a', false, 3024, 4032], ['b', true, 3024, 4032]]);
		expect(next).toBe('tok');
	});
	it('rejects items it cannot read instead of guessing', () => {
		expect(parseItem(['a', ['http://evil.example/x', 1, 1], 1, '', 0, 1])).toBeNull();
		expect(() => parseSharePage(page([item('a'), ['broken']], null))).toThrow(/unreadable/);
		expect(() => parseSharePage('<html>changed</html>')).toThrow(/not found/);
	});
	it('reads later pages from the batch endpoint', () => {
		expect(parseBatchResponse(batch([item('c')], null)).items[0].id).toBe('c');
	});
	it('follows the short link and pages through the album', async () => {
		const calls: string[] = [];
		const f = (async (url: string, init?: RequestInit) => {
			calls.push(init?.method ?? 'GET');
			if (url.startsWith('https://photos.app.goo.gl/'))
				return new Response(null, { status: 302, headers: { location: 'https://photos.google.com/share/ALBUM?key=KEY' } });
			if (url.startsWith('https://photos.google.com/share/')) return new Response(page([item('a'), item('b')], 'p2'));
			const body = new URLSearchParams(String(init?.body)).get('f.req')!;
			const [albumId, token, , key] = JSON.parse(JSON.parse(body)[0][0][1]);
			expect([albumId, key]).toEqual(['ALBUM', 'KEY']);
			return new Response(token === 'p2' ? batch([item('c')], 'p3') : batch([item('d')], null));
		}) as typeof fetch;
		const items = await readAlbum('https://photos.app.goo.gl/SHORT', f);
		expect(items.map((i) => i.id)).toEqual(['a', 'b', 'c', 'd']);
		expect(calls).toEqual(['GET', 'GET', 'POST', 'POST']);
	});
});
