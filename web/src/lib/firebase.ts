import { initializeApp } from 'firebase/app';
import { getAuth, onAuthStateChanged, signInAnonymously, type User } from 'firebase/auth';
import {
	addDoc,
	collection,
	doc,
	getDoc,
	getFirestore,
	limit,
	onSnapshot,
	orderBy,
	query,
	serverTimestamp,
	Timestamp,
	where,
	type Unsubscribe
} from 'firebase/firestore';
import config from '../../../firebase/client-config.json';
import { parseDomainEvent, parseTelemetry, SCHEMA, type DomainEvent, type TelemetryEvent, type UserEvent } from './events';

const app = initializeApp(config);
export const auth = getAuth(app);
export const db = getFirestore(app);

let ready: Promise<User> | null = null;

/** Anonymous, persistent browser identity; no sign-in screen. */
export function signIn(): Promise<User> {
	if (!ready)
		ready = new Promise((resolve, reject) => {
			const stop = onAuthStateChanged(auth, (u) => {
				if (u) {
					stop();
					resolve(u);
				}
			});
			signInAnonymously(auth).catch(reject);
		});
	return ready;
}

type Listener<T> = (events: T[], error?: Error) => void;

/** Live, complete stream of domain events (fold input for the frame list). */
export function watchEvents(cb: Listener<DomainEvent>): Unsubscribe {
	return onSnapshot(
		query(collection(db, 'events'), orderBy('receivedAt')),
		(snap) => {
			const out: DomainEvent[] = [];
			for (const d of snap.docs) {
				// pending local writes have no server time yet; skip until confirmed
				if (d.metadata.hasPendingWrites) continue;
				const e = parseDomainEvent(d.id, d.data());
				if (e) out.push(e);
			}
			cb(out);
		},
		(err) => cb([], err)
	);
}

/** Recent telemetry across all frames (for last-seen / battery on the list). */
export function watchRecentTelemetry(n: number, cb: Listener<TelemetryEvent>): Unsubscribe {
	return onSnapshot(
		query(collection(db, 'telemetry'), orderBy('receivedAt', 'desc'), limit(n)),
		(snap) => cb(snap.docs.map((d) => parseTelemetry(d.id, d.data())).filter((e) => e !== null)),
		(err) => cb([], err)
	);
}

/** Recent telemetry for one frame (log viewer). */
export function watchFrameTelemetry(frameId: string, n: number, cb: Listener<TelemetryEvent>): Unsubscribe {
	return onSnapshot(
		query(collection(db, 'telemetry'), where('frameId', '==', frameId), orderBy('receivedAt', 'desc'), limit(n)),
		(snap) => cb(snap.docs.map((d) => parseTelemetry(d.id, d.data())).filter((e) => e !== null)),
		(err) => cb([], err)
	);
}

/** Append a user-input event. */
export async function appendUserEvent<T extends UserEvent['type']>(
	frameId: string,
	type: T,
	data: Extract<UserEvent, { type: T }>['data']
): Promise<void> {
	const user = await signIn();
	await addDoc(collection(db, 'events'), {
		schema: SCHEMA,
		frameId,
		type,
		source: 'user',
		actor: user.uid,
		receivedAt: serverTimestamp(),
		clientTime: Timestamp.now(),
		data
	});
}

const images = new Map<string, Promise<string | null>>();

/**
 * A displayed image as an object URL, or null if it was never stored. Images
 * are content-addressed; the bytes are checked against the ID (first 128 bits
 * of SHA-256) so a squatted or corrupt document is never shown.
 */
export function imageUrl(id: string): Promise<string | null> {
	let p = images.get(id);
	if (!p) {
		p = (async () => {
			await signIn();
			const snap = await getDoc(doc(db, 'images', id));
			const png = snap.data()?.png;
			if (!png || typeof png.toUint8Array !== 'function') return null;
			const bytes: Uint8Array<ArrayBuffer> = new Uint8Array(png.toUint8Array());
			const hash = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
			const hex = [...hash.slice(0, 16)].map((b) => b.toString(16).padStart(2, '0')).join('');
			if (hex !== id) throw new Error(`image ${id} does not match its content`);
			return URL.createObjectURL(new Blob([bytes], { type: 'image/png' }));
		})();
		images.set(id, p);
	}
	return p;
}
