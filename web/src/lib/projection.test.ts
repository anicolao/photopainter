import { describe, expect, it } from 'vitest';
import { parseDomainEvent, type DomainEvent } from './events';
import { battery, project } from './projection';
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

describe('health', () => {
	it('classifies by time since last report', () => {
		const f = project([boot('A', 0)]).get('A')!;
		expect(health(f, HEARTBEAT_MS)).toBe('online');
		expect(health(f, 2 * HEARTBEAT_MS)).toBe('quiet');
		expect(health(f, 4 * HEARTBEAT_MS)).toBe('overdue');
	});
});
