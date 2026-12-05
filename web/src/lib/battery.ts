/**
 * Battery drain estimate from a frame's status records (pure; recomputed from
 * telemetry, nothing stored).
 *
 * Uses the latest unbroken run of on-battery readings (vbus false) and fits a
 * straight line through percent and millivolts against time. Each timer wake
 * sends exactly one status record, so the run also counts wakes.
 */
import type { StatusData, TelemetryEvent } from './events';

export interface Reading {
	at: number;
	percent?: number;
	mv?: number;
	usb: boolean;
	charging: boolean;
	awakeMs?: number;
	wake?: string;
	sleepS?: number;
	/** wakes before this one that couldn't report */
	missed?: number;
}

export interface Drain {
	/** first and last on-battery reading of the run */
	from: number;
	to: number;
	readings: number;
	/** timer wakes in the run, including ones that couldn't report */
	wakes: number;
	/** fitted slopes (negative = draining); undefined without enough spread */
	percentPerHour?: number;
	mvPerHour?: number;
	/** percent per wake cycle (one sleep + one wake), from the fit and the mean cycle length */
	percentPerWake?: number;
	/** mean seconds between wakes, and mean time awake per wake */
	meanCycleS?: number;
	meanAwakeS?: number;
	/** hours until the gauge reads 0% at the fitted rate */
	hoursToEmpty?: number;
	/** percent used so far in the run, from the first to the latest gauge reading */
	percentUsed?: number;
}

export function readings(telemetry: readonly TelemetryEvent[]): Reading[] {
	const out: Reading[] = [];
	for (const t of telemetry) {
		if (t.type !== 'status') continue;
		const d: StatusData = t.data;
		if (d.batteryPercent === undefined && d.batteryMv === undefined && d.supplyMv === undefined) continue;
		const mv = d.batteryMv ?? d.supplyMv;
		out.push({
			at: t.receivedAt,
			percent: d.batteryPercent,
			// the gauge occasionally returns nonsense (e.g. 7.6 V); drop impossible values
			mv: mv !== undefined && mv > 2500 && mv < 4500 ? mv : undefined,
			usb: d.vbus === true,
			charging: d.charging === true,
			awakeMs: d.awakeMs,
			wake: d.wake,
			sleepS: d.sleepS,
			missed: d.missedWakes
		});
	}
	return out.sort((a, b) => a.at - b.at);
}

/** Least-squares slope of y against x; undefined without two distinct x values. */
export function slope(points: readonly [number, number][]): number | undefined {
	const n = points.length;
	if (n < 2) return undefined;
	const mx = points.reduce((s, p) => s + p[0], 0) / n;
	const my = points.reduce((s, p) => s + p[1], 0) / n;
	let sxy = 0, sxx = 0;
	for (const [x, y] of points) {
		sxy += (x - mx) * (y - my);
		sxx += (x - mx) ** 2;
	}
	return sxx > 0 ? sxy / sxx : undefined;
}

const HOUR = 3600_000;

export function drain(rs: readonly Reading[]): Drain | undefined {
	// latest unbroken run of on-battery readings
	let i = rs.length;
	while (i > 0 && !rs[i - 1].usb) i--;
	const run = rs.slice(i);
	if (run.length === 0) return undefined;
	const from = run[0].at, to = run[run.length - 1].at;
	const pct = run.filter((r) => r.percent !== undefined).map((r): [number, number] => [(r.at - from) / HOUR, r.percent!]);
	const mv = run.filter((r) => r.mv !== undefined).map((r): [number, number] => [(r.at - from) / HOUR, r.mv!]);
	const timer = run.filter((r) => r.wake === 'timer');
	// wakes that couldn't get online are reported by the next one that did
	const missed = run.slice(1).reduce((s, r) => s + (r.missed ?? 0), 0);
	const d: Drain = { from, to, readings: run.length, wakes: timer.length + missed };
	// need at least half an hour of data before a slope means anything
	if (to - from >= HOUR / 2) {
		d.percentPerHour = slope(pct);
		d.mvPerHour = slope(mv);
	}
	if (run.length >= 2) d.meanCycleS = (to - from) / 1000 / (run.length - 1 + missed);
	const awake = timer.filter((r) => r.awakeMs !== undefined);
	if (awake.length) d.meanAwakeS = awake.reduce((s, r) => s + r.awakeMs!, 0) / awake.length / 1000;
	if (d.percentPerHour !== undefined && d.meanCycleS !== undefined) d.percentPerWake = (d.percentPerHour * d.meanCycleS) / 3600;
	const last = pct.length ? pct[pct.length - 1][1] : undefined;
	if (last !== undefined && d.percentPerHour !== undefined && d.percentPerHour < 0) d.hoursToEmpty = last / -d.percentPerHour;
	if (pct.length >= 2) d.percentUsed = pct[0][1] - pct[pct.length - 1][1];
	return d;
}
