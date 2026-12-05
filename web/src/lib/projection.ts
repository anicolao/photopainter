/**
 * Pure projection of the event streams into per-frame state. Nothing here is
 * stored: it is recomputed from events whenever they change.
 */
import { compareEvents, type BootData, type ContentFailedData, type DomainEvent, type RefreshData, type StatusData, type TelemetryEvent, type WifiData } from './events';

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
	/** Latest observation that included a battery reading (boot or status). */
	lastBattery?: { at: number; data: StatusData };
	/** Latest successful content refresh: what the panel shows, if lastRefresh is this. */
	lastContent?: { at: number; data: RefreshData };
	/** Unresolved content problem (cleared by a later content refresh or recovery). */
	contentError?: { at: number; data: ContentFailedData };
	lastError?: { at: number; message: string };
	/** When a user removed it from the list (cleared by "restored"). */
	removedAt?: number;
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
				noteBattery(f, e.receivedAt, e.data);
				break;
			case 'wifiConnected':
				f.wifi = { at: e.receivedAt, data: e.data };
				break;
			case 'displayRefreshed':
				f.lastRefresh = { at: e.receivedAt, data: e.data };
				if (e.data.screen === 'content' && e.data.ok) {
					f.lastContent = { at: e.receivedAt, data: e.data };
					f.contentError = undefined;
				}
				break;
			case 'contentFailed':
				f.contentError = { at: e.receivedAt, data: e.data };
				break;
			case 'contentRecovered':
				f.contentError = undefined;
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
		if (t.type === 'status') {
			f.lastStatus = { at: t.receivedAt, data: t.data };
			noteBattery(f, t.receivedAt, t.data);
		}
		else if (t.data.level === 'E') f.lastError = { at: t.receivedAt, message: `${t.data.tag}: ${t.data.message}` };
	}

	for (const f of frames.values()) if (!f.name) f.name = f.deviceId ? `PhotoPainter-${f.deviceId}` : f.frameId.slice(0, 8);
	return frames;
}

function noteBattery(f: FrameState, at: number, d: StatusData) {
	if (d.batteryMv === undefined && d.batteryPercent === undefined && d.supplyMv === undefined) return;
	if (!f.lastBattery || at >= f.lastBattery.at) f.lastBattery = { at, data: d };
}

/** The content image the panel shows now, if its last refresh was content. */
export function displayed(f: FrameState): { at: number; data: RefreshData } | undefined {
	return f.lastContent && f.lastRefresh && f.lastRefresh.at === f.lastContent.at ? f.lastContent : undefined;
}

function applyUser(f: FrameState, e: DomainEvent) {
	if (e.type === 'renamed') {
		f.name = e.data.name;
		f.renamed = true;
	} else if (e.type === 'contentUrlSet') {
		f.contentUrl = e.data.url;
	} else if (e.type === 'removed') {
		f.removedAt = e.receivedAt;
	} else if (e.type === 'restored') {
		f.removedAt = undefined;
	}
}

/** Removed from the list and silent since: a frame that reports again comes back by itself. */
export function isRemoved(f: FrameState): boolean {
	return f.removedAt !== undefined && f.removedAt > f.lastSeen;
}

/**
 * Battery from the most recent observation that has a reading. (Boot events
 * from firmware before 0.3.0 carry none; picking the newest observation
 * regardless made the battery vanish after every reboot.)
 */
export function battery(f: FrameState): { percent?: number; mv?: number; supplyOnly?: boolean; charging?: boolean; vbus?: boolean; at: number } | undefined {
	const b = f.lastBattery;
	if (!b) return undefined;
	const supplyOnly = b.data.batteryMv === undefined && b.data.batteryPercent === undefined;
	return { percent: b.data.batteryPercent, mv: b.data.batteryMv ?? b.data.supplyMv, supplyOnly, charging: b.data.charging, vbus: b.data.vbus, at: b.at };
}
