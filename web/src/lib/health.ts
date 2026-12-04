import type { FrameState } from './projection';

export type Health = 'online' | 'quiet' | 'overdue';

/** Frames send a status heartbeat every 15 minutes while awake. */
export const HEARTBEAT_MS = 15 * 60 * 1000;

/**
 * Classify a frame from the time since it last reported. This is a statement
 * about communication, not proof the device is dead (see design notes §3).
 */
export function health(f: FrameState, now: number): Health {
	const age = now - f.lastSeen;
	if (age <= HEARTBEAT_MS + 5 * 60 * 1000) return 'online';
	if (age <= 3 * HEARTBEAT_MS) return 'quiet';
	return 'overdue';
}

export function ago(ms: number, now: number): string {
	const s = Math.max(0, Math.round((now - ms) / 1000));
	if (s < 60) return `${s}s ago`;
	const m = Math.round(s / 60);
	if (m < 60) return `${m} min ago`;
	const h = Math.round(m / 60);
	if (h < 48) return `${h} h ago`;
	return `${Math.round(h / 24)} days ago`;
}
