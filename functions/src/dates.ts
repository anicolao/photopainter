/** Small time-zone helpers built on Intl (no dependencies). Copied from hm/functions/src/dates.ts. */

export function localDate(t: Date, tz: string): string {
	return new Intl.DateTimeFormat('en-CA', { timeZone: tz, year: 'numeric', month: '2-digit', day: '2-digit' }).format(t);
}

export function localHour(t: Date, tz: string): number {
	return Number(new Intl.DateTimeFormat('en-GB', { timeZone: tz, hour: '2-digit', hourCycle: 'h23' }).format(t));
}

/** Offset of tz from UTC at instant t, in minutes. */
function offsetMinutes(t: Date, tz: string): number {
	const parts = new Intl.DateTimeFormat('en-US', {
		timeZone: tz, hourCycle: 'h23', year: 'numeric', month: 'numeric', day: 'numeric', hour: 'numeric', minute: 'numeric', second: 'numeric'
	}).formatToParts(t);
	const get = (k: string) => Number(parts.find((p) => p.type === k)!.value);
	const asUtc = Date.UTC(get('year'), get('month') - 1, get('day'), get('hour'), get('minute'), get('second'));
	return Math.round((asUtc - t.getTime()) / 60000);
}

/** The UTC instant of local wall-clock time `date` (YYYY-MM-DD) at hour:00 in tz. */
export function zonedTime(date: string, hour: number, tz: string): Date {
	const [y, m, d] = date.split('-').map(Number);
	const guess = Date.UTC(y, m - 1, d, hour);
	let t = new Date(guess - offsetMinutes(new Date(guess), tz) * 60000);
	t = new Date(guess - offsetMinutes(t, tz) * 60000); // settle across DST changes
	return t;
}

export function addDays(date: string, n: number): string {
	const [y, m, d] = date.split('-').map(Number);
	return new Date(Date.UTC(y, m - 1, d + n)).toISOString().slice(0, 10);
}

export function dayNumber(date: string): number {
	const [y, m, d] = date.split('-').map(Number);
	return Date.UTC(y, m - 1, d) / 86400000;
}
