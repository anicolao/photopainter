// Runs against the Firestore emulator: npm run test:rules
import { readFileSync } from 'node:fs';
import { afterAll, beforeAll, beforeEach, describe, it } from 'vitest';
import { assertFails, assertSucceeds, initializeTestEnvironment, type RulesTestEnvironment } from '@firebase/rules-unit-testing';
import { Bytes, doc, serverTimestamp, setDoc, Timestamp, updateDoc, deleteDoc, getDoc } from 'firebase/firestore';

let env: RulesTestEnvironment;

beforeAll(async () => {
	env = await initializeTestEnvironment({
		projectId: 'demo-photopainter',
		firestore: { rules: readFileSync(new URL('../../firebase/firestore.rules', import.meta.url), 'utf8') }
	});
});
afterAll(() => env.cleanup());
beforeEach(() => env.clearFirestore());

const db = (uid: string) => env.authenticatedContext(uid).firestore();

const frameEvent = (uid: string, type = 'boot', data: object = { deviceId: '9FE0', fw: '0.2.0' }) => ({
	schema: 1, frameId: uid, type, source: 'frame', actor: uid,
	receivedAt: serverTimestamp(), bootId: 'boot-1', uptimeMs: 1234, data
});
const userEvent = (uid: string, frameId: string, type: string, data: object) => ({
	schema: 1, frameId, type, source: 'user', actor: uid,
	receivedAt: serverTimestamp(), clientTime: Timestamp.now(), data
});

describe('events', () => {
	it('lets a frame append events about itself', async () => {
		await assertSucceeds(setDoc(doc(db('frameA'), 'events/e1'), frameEvent('frameA')));
	});
	it('rejects a frame writing as another frame', async () => {
		await assertFails(setDoc(doc(db('frameA'), 'events/e1'), { ...frameEvent('frameA'), frameId: 'frameB' }));
	});
	it('requires server receipt time', async () => {
		await assertFails(setDoc(doc(db('frameA'), 'events/e1'), { ...frameEvent('frameA'), receivedAt: Timestamp.now() }));
	});
	it('rejects unknown frame event types and extra fields', async () => {
		await assertFails(setDoc(doc(db('frameA'), 'events/e1'), frameEvent('frameA', 'renamed', { name: 'x' })));
		await assertFails(setDoc(doc(db('frameA'), 'events/e2'), { ...frameEvent('frameA'), extra: 1 }));
	});
	it('lets any signed-in user rename or configure a frame', async () => {
		await assertSucceeds(setDoc(doc(db('admin'), 'events/u1'), userEvent('admin', 'frameA', 'renamed', { name: 'Kitchen' })));
		await assertSucceeds(setDoc(doc(db('admin'), 'events/u2'), userEvent('admin', 'frameA', 'contentUrlSet', { url: 'https://example.com/a.png' })));
		await assertSucceeds(setDoc(doc(db('admin'), 'events/u3'), userEvent('admin', 'frameA', 'contentUrlSet', { url: '' })));
		await assertSucceeds(setDoc(doc(db('admin'), 'events/u4'), userEvent('admin', 'frameA', 'removed', {})));
		await assertSucceeds(setDoc(doc(db('admin'), 'events/u5'), userEvent('admin', 'frameA', 'restored', {})));
	});
	it('validates user input', async () => {
		await assertFails(setDoc(doc(db('admin'), 'events/u1'), userEvent('admin', 'frameA', 'renamed', { name: '' })));
		await assertFails(setDoc(doc(db('admin'), 'events/u2'), userEvent('admin', 'frameA', 'contentUrlSet', { url: 'javascript:alert(1)' })));
		await assertFails(setDoc(doc(db('admin'), 'events/u3'), userEvent('admin', 'frameA', 'boot', { deviceId: 'x', fw: 'y' })));
		await assertFails(setDoc(doc(db('admin'), 'events/u5'), userEvent('admin', 'frameA', 'removed', { why: 'x' })));
		await assertFails(setDoc(doc(db('admin'), 'events/u4'), { ...userEvent('admin', 'frameA', 'renamed', { name: 'x' }), actor: 'someoneElse' }));
	});
	it('is append-only', async () => {
		await assertSucceeds(setDoc(doc(db('frameA'), 'events/e1'), frameEvent('frameA')));
		await assertFails(updateDoc(doc(db('frameA'), 'events/e1'), { type: 'wifiConnected' }));
		await assertFails(deleteDoc(doc(db('frameA'), 'events/e1')));
		await assertFails(setDoc(doc(db('frameA'), 'events/e1'), frameEvent('frameA')));
	});
	it('requires sign-in to read', async () => {
		await assertFails(getDoc(doc(env.unauthenticatedContext().firestore(), 'events/e1')));
		await assertSucceeds(getDoc(doc(db('anyone'), 'events/e1')));
	});
});

describe('content', () => {
	const png = (n: number) => Bytes.fromUint8Array(new Uint8Array(n).fill(7));
	const id = '0123456789abcdef0123456789abcdef';
	it('accepts content-addressed images and identical rewrites, not changes', async () => {
		await assertSucceeds(setDoc(doc(db('frameA'), `images/${id}`), { png: png(5000) }));
		await assertSucceeds(setDoc(doc(db('frameA'), `images/${id}`), { png: png(5000) }));
		await assertFails(setDoc(doc(db('frameA'), `images/${id}`), { png: png(4000) }));
		await assertFails(deleteDoc(doc(db('frameA'), `images/${id}`)));
		await assertSucceeds(getDoc(doc(db('admin'), `images/${id}`)));
	});
	it('rejects bad image IDs, oversize images and extra fields', async () => {
		await assertFails(setDoc(doc(db('frameA'), 'images/not-a-hash'), { png: png(10) }));
		await assertFails(setDoc(doc(db('frameA'), `images/${id.replace('0', '1')}`), { png: png(65537) }));
		await assertFails(setDoc(doc(db('frameA'), `images/${id.replace('0', '2')}`), { png: png(10), name: 'x' }));
		await assertFails(setDoc(doc(env.unauthenticatedContext().firestore(), `images/${id.replace('0', '3')}`), { png: png(10) }));
	});
	it('accepts content failure reports from the frame', async () => {
		await assertSucceeds(setDoc(doc(db('frameA'), 'events/c1'), frameEvent('frameA', 'contentFailed', { url: 'https://x/y', status: 502, error: 'server returned HTTP 502' })));
		await assertFails(setDoc(doc(db('frameA'), 'events/c2'), frameEvent('frameA', 'contentFailed', { url: 'https://x/y', status: '502', error: 'e' })));
		await assertSucceeds(setDoc(doc(db('frameA'), 'events/c3'), frameEvent('frameA', 'contentRecovered', { url: 'https://x/y' })));
	});
	it('accepts firmware update reports from the frame', async () => {
		await assertSucceeds(setDoc(doc(db('frameA'), 'events/f1'), frameEvent('frameA', 'firmwareUpdate', { from: '0.5.0', to: '0.5.1', ok: true, bytes: 1249280, ms: 19146 })));
		await assertSucceeds(setDoc(doc(db('frameA'), 'events/f2'), frameEvent('frameA', 'firmwareUpdate', { from: '0.5.0', to: '0.5.1', ok: false, error: 'ESP_ERR_OTA_VALIDATE_FAILED', bytes: 1, ms: 2 })));
		await assertFails(setDoc(doc(db('frameA'), 'events/f3'), frameEvent('frameA', 'firmwareUpdate', { from: '0.5.0', to: '0.5.1', ok: 'yes' })));
		await assertSucceeds(setDoc(doc(db('frameA'), 'events/f4'), frameEvent('frameA', 'firmwareRollback', { failed: '0.5.2', running: '0.5.1' })));
		await assertFails(setDoc(doc(db('frameA'), 'events/f5'), frameEvent('frameA', 'firmwareRollback', { failed: '0.5.2', running: '0.5.1', url: 'x' })));
	});
	it('accepts wake-deadline reports from the frame', async () => {
		await assertSucceeds(setDoc(doc(db('frameA'), 'events/w1'), frameEvent('frameA', 'wakeDeadline', { stage: 'fetch', detail: 'us-central1-hm-anicolao.cloudfunctions.net', awakeMs: 180012, freeHeap: 20480, deadlineS: 180, fw: '0.3.12-esp8266' })));
		await assertFails(setDoc(doc(db('frameA'), 'events/w2'), frameEvent('frameA', 'wakeDeadline', { stage: '', awakeMs: 1 })));
		await assertFails(setDoc(doc(db('frameA'), 'events/w3'), frameEvent('frameA', 'wakeDeadline', { stage: 'fetch', awakeMs: 1, url: 'x' })));
		await assertFails(setDoc(doc(db('admin'), 'events/w4'), userEvent('admin', 'frameA', 'wakeDeadline', { stage: 'fetch', awakeMs: 1 })));
	});
});

describe('telemetry', () => {
	it('accepts status and bounded log lines from the frame itself', async () => {
		await assertSucceeds(setDoc(doc(db('frameA'), 'telemetry/t1'), frameEvent('frameA', 'status', { batteryMv: 4000, rssi: -60 })));
		await assertSucceeds(setDoc(doc(db('frameA'), 'telemetry/t2'), frameEvent('frameA', 'log', { level: 'W', tag: 'wifi', message: 'lost signal' })));
	});
	it('rejects bad log lines and user writes', async () => {
		await assertFails(setDoc(doc(db('frameA'), 'telemetry/t1'), frameEvent('frameA', 'log', { level: 'X', tag: 't', message: 'm' })));
		await assertFails(setDoc(doc(db('frameA'), 'telemetry/t2'), frameEvent('frameA', 'log', { level: 'E', tag: 't', message: 'm'.repeat(1025) })));
		await assertFails(setDoc(doc(db('admin'), 'telemetry/t3'), userEvent('admin', 'frameA', 'renamed', { name: 'x' })));
	});
});
