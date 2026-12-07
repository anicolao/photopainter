import { describe, expect, it } from 'vitest';
import type { AlbumItem } from '../src/album.js';
import { FRAMES, type FrameConfig } from '../src/config.js';
import { choose, type RotationState } from '../src/select.js';

const DAY = 86400000, HOUR = 3600000;
const f: FrameConfig = { ...Object.values(FRAMES)[0], periodMs: 3 * HOUR, recent: 5, oldEvery: 100, dayStartHour: 7, dayEndHour: 22, tz: 'America/Toronto' };
const noon = Date.parse('2026-12-07T17:00:00Z'); // 12:00 in Toronto
const photo = (id: string, addedDaysAgo: number, takenDaysAgo = addedDaysAgo, video = false): AlbumItem => ({
	id, url: `https://lh3.googleusercontent.com/pw/${id}`, width: 3024, height: 4032, taken: noon - takenDaysAgo * DAY, added: noon - addedDaysAgo * DAY, video
});
const album = Array.from({ length: 20 }, (_, i) => photo(`p${i}`, i * 10)); // p0 newest, p19 190 days old

function run(state: RotationState | null, items: AlbumItem[], t: number) {
	const c = choose(state, items, t, f)!;
	return { c, id: c.item.id };
}

describe('photo selection', () => {
	it('starts with the most recently added photo, treating the existing album as seen', () => {
		const { c, id } = run(null, album, noon);
		expect(id).toBe('p0');
		expect(c.state.kind).toBe('recent');
		expect(c.next - noon).toBe(3 * HOUR);
	});
	it('keeps a photo for its period, then rotates through the recent photos only', () => {
		let { c } = run(null, album, noon);
		expect(run(c.state, album, noon + 2 * HOUR).c.changed).toBe(false);
		const seen: string[] = [c.item.id];
		let t = noon;
		for (let i = 0; i < 9; i++) {
			t += 3 * HOUR;
			if (new Date(t).getUTCHours() >= 3 && new Date(t).getUTCHours() < 12) t += 9 * HOUR; // skip the night
			c = choose(c.state, album, t, f)!;
			seen.push(c.item.id);
		}
		expect(new Set(seen)).toEqual(new Set(['p0', 'p1', 'p2', 'p3', 'p4']));
		expect(seen.slice(0, 5).sort()).toEqual(['p0', 'p1', 'p2', 'p3', 'p4']); // each once before repeats
	});
	it('shows a newly added photo straight away, a batch in the order taken, then resumes', () => {
		let { c } = run(null, album, noon);
		const batch = [photo('n2', 0, 3), photo('n1', 0, 5)].map((p) => ({ ...p, added: noon + HOUR }));
		const withNew = [...batch, ...album];
		c = choose(c.state, withNew, noon + HOUR + 60000, f)!;
		expect([c.item.id, c.state.kind, c.changed]).toEqual(['n1', 'new', true]);
		// the second new photo waits its turn rather than replacing the first at once
		expect(choose(c.state, withNew, noon + 2 * HOUR, f)!.item.id).toBe('n1');
		c = choose(c.state, withNew, noon + 4.5 * HOUR, f)!;
		expect(c.item.id).toBe('n2');
		c = choose(c.state, withNew, noon + 8 * HOUR, f)!;
		expect(c.state.kind).toBe('recent');
	});
	it('does not change overnight, and resumes in the morning', () => {
		const { c } = run(null, album, noon);
		const night = Date.parse('2026-12-08T05:00:00Z'); // midnight in Toronto
		const n = choose(c.state, album, night, f)!;
		expect(n.changed).toBe(false);
		expect(new Date(n.next).toISOString()).toBe('2026-12-08T12:00:00.000Z'); // 07:00 Toronto
		const newOvernight = [{ ...photo('late', 0), added: night }, ...album];
		expect(choose(c.state, newOvernight, night, f)!.changed).toBe(false);
		expect(choose(c.state, newOvernight, Date.parse('2026-12-08T12:05:00Z'), f)!.item.id).toBe('late');
	});
	it('pushes a period that would end overnight to the next morning', () => {
		const evening = Date.parse('2026-12-08T01:00:00Z'); // 20:00 Toronto
		const { c } = run(null, album, evening);
		expect(new Date(c.next).toISOString()).toBe('2026-12-08T12:00:00.000Z');
	});
	it('every 100th photo is an old one from about this time of year', () => {
		const old = [photo('y1', 400, 365), photo('y1b', 400, 380), photo('y2', 800, 730), photo('notold', 400, 200)];
		const items = [...album, ...old];
		const s: RotationState = { ...run(null, items, noon).c.state, slot: 99 };
		const c = choose({ ...s, since: noon - 4 * HOUR }, items, noon, f)!;
		expect([c.state.slot, c.state.kind]).toEqual([100, 'old']);
		expect(c.item.id).toBe('y1'); // a year ago today beats two years ago today and a year ago plus 15 days
		const c2 = choose({ ...c.state, slot: 199, since: noon - 4 * HOUR }, items, noon + HOUR, f)!;
		expect(c2.item.id).toBe('y2'); // then the next best old photo, not the same one again
	});
	it('ignores videos, and moves on when the current photo leaves the album', () => {
		const { c } = run(null, [photo('v', 0, 0, true), ...album], noon);
		expect(c.item.id).toBe('p0');
		const n = choose(c.state, album.slice(1), noon + HOUR, f)!;
		expect([n.item.id, n.changed]).toEqual(['p1', true]);
		expect('p0' in n.state.shown).toBe(false);
	});
});
