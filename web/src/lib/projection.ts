/**
 * Pure projection of the event streams into per-frame state. Nothing here is
 * stored: it is recomputed from events whenever they change.
 */
import { compareEvents, type BootData, type DomainEvent, type RefreshData, type StatusData, type TelemetryEvent, type WifiData } from './events';

export interface FrameState {
	frameId: string;
	/** User-chosen name, else the frame's own default. */
	name: string;
	renamed: boolean;
	deviceId: string;
	contentUrl: string;
	firstSeen: number;
	lastSeen: number;
	boots: number;
	lastBoot?: { at: number; bootId: string; data: BootData };
	wifi?: { at: number; data: WifiData };
	lastRefresh?: { at: number; data: RefreshData };
	lastStatus?: { at: number; data: StatusData };
	lastError?: { at: number; message: string };
}

export type Frames = Map<string, FrameState>;

function blank(frameId: string, at: number): FrameState {
	return {
		frameId,
		name: '',
		renamed: false,
		deviceId: '',
		contentUrl: '',
		firstSeen: at,
		lastSeen: at,
		boots: 0
	};
}

/**
 * Fold domain events into frames. Only frames that have themselves reported
 * (a frame-sourced event) are listed; user events about unknown IDs are kept
 * and applied if that frame appears later.
 */
export function project(events: readonly DomainEvent[], telemetry: readonly TelemetryEvent[] = []): Frames {
	const frames: Frames = new Map();
	const pendingUser: DomainEvent[] = [];
	const get = (id: string, at: number) => {
		let f = frames.get(id);
		if (!f) frames.set(id, (f = blank(id, at)));
		return f;
	};

	for (const e of [...events].sort(compareEvents)) {
		if (e.source === 'user') {
			const f = frames.get(e.frameId);
			if (f) applyUser(f, e);
			else pendingUser.push(e);
			continue;
		}
		const f = get(e.frameId, e.receivedAt);
		f.lastSeen = Math.max(f.lastSeen, e.receivedAt);
		switch (e.type) {
			case 'boot':
				f.boots++;
				f.deviceId = e.data.deviceId;
				if (!f.renamed) f.name = `PhotoPainter-${e.data.deviceId}`;
				f.lastBoot = { at: e.receivedAt, bootId: e.bootId, data: e.data };
				break;
			case 'wifiConnected':
				f.wifi = { at: e.receivedAt, data: e.data };
				break;
			case 'displayRefreshed':
				f.lastRefresh = { at: e.receivedAt, data: e.data };
				break;
		}
	}
	// user events that arrived before the frame's first report
	for (const e of pendingUser) {
		const f = frames.get(e.frameId);
		if (f) applyUser(f, e);
	}

	for (const t of [...telemetry].sort(compareEvents)) {
		const f = frames.get(t.frameId);
		if (!f) continue;
		f.lastSeen = Math.max(f.lastSeen, t.receivedAt);
		if (t.type === 'status') f.lastStatus = { at: t.receivedAt, data: t.data };
		else if (t.data.level === 'E') f.lastError = { at: t.receivedAt, message: `${t.data.tag}: ${t.data.message}` };
	}

	for (const f of frames.values()) if (!f.name) f.name = f.deviceId ? `PhotoPainter-${f.deviceId}` : f.frameId.slice(0, 8);
	return frames;
}

function applyUser(f: FrameState, e: DomainEvent) {
	if (e.type === 'renamed') {
		f.name = e.data.name;
		f.renamed = true;
	} else if (e.type === 'contentUrlSet') {
		f.contentUrl = e.data.url;
	}
}

/** Battery reading from the most recent observation (status or boot). */
export function battery(f: FrameState): { percent?: number; mv?: number; charging?: boolean; vbus?: boolean; at: number } | undefined {
	const s = f.lastStatus, b = f.lastBoot;
	const src = s && (!b || s.at >= b.at) ? s : b;
	if (!src) return undefined;
	const d = src.data;
	if (d.batteryMv === undefined && d.batteryPercent === undefined) return undefined;
	return { percent: d.batteryPercent, mv: d.batteryMv, charging: d.charging, vbus: d.vbus, at: src.at };
}
