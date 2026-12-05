import { describe, expect, it } from 'vitest';
import { parseDomainEvent, parseTelemetry, type DomainEvent, type TelemetryEvent } from './events';
import { battery, displayed, project } from './projection';
import { health, HEARTBEAT_MS } from './health';

let n = 0;
const frame = (frameId: string, at: number, type: string, data: object): DomainEvent =>
	parseDomainEvent(`e${++n}`, { schema: 1, frameId, actor: frameId, receivedAt: at, source: 'frame', bootId: 'b1', uptimeMs: 10, type, data })!;
const user = (frameId: string, at: number, type: string, data: object): DomainEvent =>
	parseDomainEvent(`e${++n}`, { schema: 1, frameId, actor: 'admin', receivedAt: at, source: 'user', type, data })!;
const boot = (id: string, at: number, extra = {}) => frame(id, at, 'boot', { deviceId: '9FE0', fw: '0.2.0', ...extra });

describe('parse', () => {
	it('rejects malformed events', () => {
		expect(parseDomainEvent('x', { schema: 1, frameId: 'f', actor: 'f', receivedAt: 1, source: 'frame', type: 'boot', data: {} })).toBeNull();
		expect(parseDomainEvent('x', { schema: 2, frameId: 'f', actor: 'a', receivedAt: 1, source: 'user', type: 'renamed', data: { name: 'x' } })).toBeNull();
		expect(parseDomainEvent('x', { schema: 1, frameId: 'f', actor: 'a', receivedAt: 1, source: 'user', type: 'bogus', data: {} })).toBeNull();
	});
});

describe('project', () => {
	it('lists only frames that reported, with a default name', () => {
		const frames = project([boot('A', 100), user('ghost', 50, 'renamed', { name: 'Nope' })]);
		expect([...frames.keys()]).toEqual(['A']);
		expect(frames.get('A')!.name).toBe('PhotoPainter-9FE0');
		expect(frames.get('A')!.boots).toBe(1);
	});

	it('applies the latest rename regardless of input order, and keeps it across boots', () => {
		const frames = project([boot('A', 300), user('A', 200, 'renamed', { name: 'Kitchen' }), boot('A', 100), user('A', 150, 'renamed', { name: 'Hall' })]);
		const f = frames.get('A')!;
		expect(f.name).toBe('Kitchen');
		expect(f.boots).toBe(2);
		expect(f.lastBoot!.at).toBe(300);
	});

	it('applies user events received before the frame first reported', () => {
		const f = project([user('A', 10, 'contentUrlSet', { url: 'https://x/y.png' }), boot('A', 20)]).get('A')!;
		expect(f.contentUrl).toBe('https://x/y.png');
	});

	it('tracks wifi and battery', () => {
		const f = project([boot('A', 1, { batteryPercent: 80, batteryMv: 4000 }), frame('A', 2, 'wifiConnected', { ssid: 'Net', rssi: -50, ip: '10.0.0.2' })]).get('A')!;
		expect(f.wifi!.data.ssid).toBe('Net');
		expect(battery(f)!.percent).toBe(80);
		expect(f.lastSeen).toBe(2);
	});
});

describe('removing a frame', () => {
	it('hides it until it reports again, or is restored', async () => {
		const { isRemoved } = await import('./projection');
		expect(isRemoved(project([boot('A', 100), user('A', 200, 'removed', {})]).get('A')!)).toBe(true);
		expect(isRemoved(project([boot('A', 100), user('A', 200, 'removed', {}), boot('A', 300)]).get('A')!)).toBe(false);
		expect(isRemoved(project([boot('A', 100), user('A', 200, 'removed', {}), user('A', 250, 'restored', {})]).get('A')!)).toBe(false);
	});
});

describe('battery', () => {
	const status = (id: string, at: number, data: object): TelemetryEvent =>
		parseTelemetry(`t${++n}`, { schema: 1, frameId: id, actor: id, receivedAt: at, source: 'frame', bootId: 'b1', uptimeMs: 10, type: 'status', data })!;
	it('keeps the last reading when a newer boot has none', () => {
		const f = project([boot('A', 300, { vbus: true })], [status('A', 200, { batteryPercent: 26, batteryMv: 3753 })]).get('A')!;
		expect(battery(f)).toMatchObject({ percent: 26, mv: 3753, at: 200 });
	});
	it('falls back to the supply rail for frames without a gauge', () => {
		const f = project([boot('A', 100, {})], [status('A', 200, { supplyMv: 2997 })]).get('A')!;
		expect(battery(f)).toMatchObject({ mv: 2997, supplyOnly: true, at: 200 });
	});
	it('prefers the newest reading, boot or status', () => {
		const f = project([boot('A', 300, { batteryPercent: 30 })], [status('A', 200, { batteryPercent: 26 })]).get('A')!;
		expect(battery(f)!.percent).toBe(30);
	});
});

describe('content', () => {
	const shown = (at: number, image: string) =>
		frame('A', at, 'displayRefreshed', { screen: 'content', ok: true, durationMs: 20000, url: 'https://x', image });
	it('shows the image while content is what the panel last displayed', () => {
		const f = project([boot('A', 1), shown(2, 'aa')]).get('A')!;
		expect(displayed(f)!.data.image).toBe('aa');
		const g = project([boot('A', 1), shown(2, 'aa'), frame('A', 3, 'displayRefreshed', { screen: 'connected', ok: true, durationMs: 1 })]).get('A')!;
		expect(displayed(g)).toBeUndefined();
	});
	it('tracks an unresolved failure until recovery or new content', () => {
		const fail = (at: number) => frame('A', at, 'contentFailed', { url: 'https://x', status: 502, error: 'server returned HTTP 502' });
		expect(project([boot('A', 1), shown(2, 'aa'), fail(3)]).get('A')!.contentError!.data.status).toBe(502);
		expect(project([boot('A', 1), fail(3), frame('A', 4, 'contentRecovered', { url: 'https://x' })]).get('A')!.contentError).toBeUndefined();
		expect(project([boot('A', 1), fail(3), shown(5, 'bb')]).get('A')!.contentError).toBeUndefined();
		// the panel still shows the old image during a failure
		expect(displayed(project([boot('A', 1), shown(2, 'aa'), fail(3)]).get('A')!)!.data.image).toBe('aa');
	});
});

describe('health of a sleeping frame', () => {
	const status = (at: number, data: object): TelemetryEvent =>
		parseTelemetry(`t${++n}`, { schema: 1, frameId: 'A', actor: 'A', receivedAt: at, source: 'frame', bootId: 'b1', uptimeMs: 10, type: 'status', data })!;
	it('expects the next report after the announced sleep', () => {
		const f = project([boot('A', 0)], [status(1000, { sleepS: 300 })]).get('A')!;
		const min = 60_000;
		expect(health(f, 1000 + 7 * min)).toBe('online');
		expect(health(f, 1000 + 10 * min)).toBe('quiet');
		expect(health(f, 1000 + 20 * min)).toBe('overdue');
	});
});

describe('health', () => {
	it('classifies by time since last report', () => {
		const f = project([boot('A', 0)]).get('A')!;
		expect(health(f, HEARTBEAT_MS)).toBe('online');
		expect(health(f, 2 * HEARTBEAT_MS)).toBe('quiet');
		expect(health(f, 4 * HEARTBEAT_MS)).toBe('overdue');
	});
});
