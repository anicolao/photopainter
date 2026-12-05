import { describe, expect, it } from 'vitest';
import { drain, slope, type Reading } from './battery';

const min = 60_000;
const r = (m: number, percent: number, mv: number, usb = false): Reading => ({
	at: m * min, percent, mv, usb, charging: false, wake: 'timer', awakeMs: 16000, sleepS: 300
});

describe('slope', () => {
	it('fits a line', () => {
		expect(slope([[0, 10], [1, 8], [2, 6]])).toBeCloseTo(-2);
		expect(slope([[1, 5]])).toBeUndefined();
	});
});

describe('drain', () => {
	it('uses only the latest on-battery run', () => {
		const rs = [r(0, 100, 4200, true), r(5, 100, 4200, true)];
		for (let i = 0; i <= 24; i++) rs.push(r(10 + 5 * i, 90 - i * 0.25, 4100 - i * 2));
		const d = drain(rs)!;
		expect(d.readings).toBe(25);
		expect(d.wakes).toBe(25);
		expect(d.percentPerHour).toBeCloseTo(-3); // 0.25% per 5 min
		expect(d.mvPerHour).toBeCloseTo(-24);
		expect(d.meanCycleS).toBeCloseTo(300);
		expect(d.percentPerWake).toBeCloseTo(-0.25);
		expect(d.hoursToEmpty).toBeCloseTo(84 / 3);
		expect(d.percentUsed).toBeCloseTo(6);
		expect(d.meanAwakeS).toBeCloseTo(16);
	});
	it('gives no rate before half an hour of data, and nothing while on USB', () => {
		expect(drain([r(0, 90, 4100), r(10, 90, 4098)])!.percentPerHour).toBeUndefined();
		expect(drain([r(0, 90, 4100, true)])).toBeUndefined();
	});
	it('counts wakes that could not report into the cycle length', () => {
		const rs = [r(0, 90, 4100), r(5, 90, 4100), { ...r(20, 89, 4090), missed: 2 }, r(25, 89, 4088)];
		const d = drain(rs)!;
		expect(d.wakes).toBe(6);
		expect(d.meanCycleS).toBeCloseTo(300);
	});
	it('ignores impossible voltage readings', () => {
		const rs = [r(0, 90, 4100), { ...r(20, 90, 0), mv: undefined }, r(40, 89, 4090)];
		expect(drain(rs)!.mvPerHour).toBeCloseTo(-15);
	});
});
