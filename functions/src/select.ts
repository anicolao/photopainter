/**
 * Which photo a frame shows, and until when. Pure: state in, state out.
 *
 * - New photos (added to the album since the frame started following it) go
 *   up first, as soon as they appear, newest batch first and, within a batch,
 *   in the order they were taken.
 * - Otherwise the frame rotates through the most recently added `recent`
 *   photos, least recently shown first, changing every `periodMs`.
 * - Every `oldEvery`th photo is an old one instead: taken at least ~10 months
 *   ago, as close as possible to today's date in an earlier year ("a year ago
 *   today"), each old photo used once before any repeats.
 * - The photo changes only between dayStartHour and dayEndHour, local time.
 */
import type { AlbumItem } from './album.js';
import type { FrameConfig } from './config.js';
import { addDays, localDate, localHour, zonedTime } from './dates.js';

export type Kind = 'new' | 'recent' | 'old';

export interface RotationState {
	v: 1;
	slot: number; // photos put up so far
	current: string | null;
	kind: Kind | null;
	since: number; // ms: when current went up
	/** every photo known when the frame started following, or shown since: id -> ms last shown (0 = never) */
	shown: Record<string, number>;
	/** old photos already used: id -> ms */
	oldShown: Record<string, number>;
}

export interface Choice {
	state: RotationState;
	item: AlbumItem;
	changed: boolean;
	/** when the photo may next change (ms) */
	next: number;
}

const DAY = 86400000;
export const OLD_MIN_AGE = 300 * DAY;

export function initialState(items: AlbumItem[]): RotationState {
	return { v: 1, slot: 0, current: null, kind: null, since: 0, shown: Object.fromEntries(items.map((i) => [i.id, 0])), oldShown: {} };
}

const byNewest = (a: AlbumItem, b: AlbumItem) => b.added - a.added || b.taken - a.taken;

/** Distance in days between two dates' positions in the year (0..183). */
function yearDayDistance(a: number, b: number): number {
	const d = (((Math.round((a - b) / DAY) % 365) + 365) % 365);
	return Math.min(d, 365 - d);
}

function pickOld(items: AlbumItem[], s: RotationState, now: number): AlbumItem | null {
	const old = items.filter((i) => i.taken <= now - OLD_MIN_AGE && i.id !== s.current);
	if (!old.length) return null;
	let pool = old.filter((i) => !(i.id in s.oldShown));
	if (!pool.length) {
		s.oldShown = {}; // every old photo has had its turn: start over
		pool = old;
	}
	const score = (i: AlbumItem) => yearDayDistance(i.taken, now) * 1000 + Math.abs(now - i.taken - 365 * DAY) / DAY / 1000;
	return pool.reduce((best, i) => (score(i) < score(best) ? i : best));
}

function pickNew(unseen: AlbumItem[]): AlbumItem {
	const newestBatch = Math.max(...unseen.map((i) => i.added));
	return unseen.filter((i) => i.added === newestBatch).sort((a, b) => a.taken - b.taken)[0];
}

function pickRecent(items: AlbumItem[], s: RotationState, n: number): AlbumItem {
	let recent = [...items].sort(byNewest).slice(0, Math.max(1, n));
	if (recent.length > 1) recent = recent.filter((i) => i.id !== s.current);
	return recent.reduce((best, i) => ((s.shown[i.id] ?? 0) < (s.shown[best.id] ?? 0) ? i : best));
}

/** Start of the next local day period (dayStartHour) after now. */
function nextMorning(now: number, f: FrameConfig): number {
	const today = localDate(new Date(now), f.tz);
	const t = zonedTime(today, f.dayStartHour, f.tz).getTime();
	return t > now ? t : zonedTime(addDays(today, 1), f.dayStartHour, f.tz).getTime();
}

export function choose(prev: RotationState | null, all: AlbumItem[], now: number, f: FrameConfig): Choice | null {
	const items = all.filter((i) => !i.video);
	if (!items.length) return null;
	const s: RotationState = prev ? structuredClone(prev) : initialState(items);
	const ids = new Set(items.map((i) => i.id));
	for (const id of Object.keys(s.shown)) if (!ids.has(id)) delete s.shown[id];
	for (const id of Object.keys(s.oldShown)) if (!ids.has(id)) delete s.oldShown[id];

	const h = localHour(new Date(now), f.tz);
	const day = h >= f.dayStartHour && h < f.dayEndHour;
	const unseen = items.filter((i) => !(i.id in s.shown));
	const current = s.current ? items.find((i) => i.id === s.current) : undefined;

	const advance =
		!current || (day && ((unseen.length > 0 && s.kind !== 'new') || now >= s.since + f.periodMs));
	let item = current!;
	if (advance) {
		s.slot += 1;
		let pick: AlbumItem | null = null;
		let kind: Kind = 'recent';
		if (s.slot % f.oldEvery === 0) {
			pick = pickOld(items, s, now);
			kind = 'old';
		}
		if (!pick && unseen.length) {
			pick = pickNew(unseen);
			kind = 'new';
		}
		if (!pick) {
			pick = pickRecent(items, s, f.recent);
			kind = 'recent';
		}
		if (kind === 'old') s.oldShown[pick.id] = now;
		s.shown[pick.id] = now;
		s.current = pick.id;
		s.kind = kind;
		s.since = now;
		item = pick;
	}
	// next scheduled change: end of this photo's period, pushed to the next
	// morning if that falls in the night (new photos can still arrive sooner)
	let next = s.since + f.periodMs;
	if (!day || localHour(new Date(next), f.tz) < f.dayStartHour || localHour(new Date(next), f.tz) >= f.dayEndHour)
		next = Math.max(next, nextMorning(day ? next : now, f));
	return { state: s, item, changed: advance, next: Math.max(next, now + 60000) };
}
