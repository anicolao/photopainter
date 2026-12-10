/**
 * Event schema shared by frames (firmware) and the admin UI.
 *
 * Events record only facts that cannot be recomputed later: user input,
 * observations a frame made (boot, Wi-Fi, battery, display refresh) and log
 * lines. All derived state lives in projection.ts.
 */

export const SCHEMA = 1;

interface Base {
	id: string;
	frameId: string;
	actor: string;
	/** Server receipt time (ms since epoch); authoritative ordering. */
	receivedAt: number;
	/** Client clock when the event happened, if the client had a trustworthy clock. */
	clientTime?: number;
}

interface FrameBase extends Base {
	source: 'frame';
	bootId: string;
	uptimeMs: number;
}

export interface BootData {
	deviceId: string;
	fw: string;
	idf?: string;
	resetReason?: string;
	batteryMv?: number;
	batteryPercent?: number;
	/** ESP8266 frames: the chip's own supply rail (no battery gauge). */
	supplyMv?: number;
	vbus?: boolean;
	charging?: boolean;
	display?: { width: number; height: number; palette: string };
	/** Summary of a panic saved by the previous run (decode with addr2line on the matching ELF). */
	crash?: { task: string; pc: string; backtrace: string; cause?: number; vaddr?: string; elf?: string };
	/** Raw AXP2101 power-on source / power-off cause latches. */
	pmicOn?: number;
	pmicOff?: number;
	/** Whether the PMIC kept power through whatever restarted the frame (its
	 *  scratch-register marker survived): false means a battery/PMIC power loss. */
	pmicKept?: boolean;
	/** If kept: what the frame had last told the PMIC it was doing. */
	pmicPrev?: 'awake' | 'asleep' | 'unknown';
}

export interface WifiData {
	ssid: string;
	rssi: number;
	ip: string;
	channel?: number;
	connectMs?: number;
}

export interface RefreshData {
	/** 'setup' | 'connected' | 'content' */
	screen: string;
	ok: boolean;
	durationMs: number;
	/** content refreshes: what was fetched and shown */
	url?: string;
	/** images/<image>: the PNG, if it was small enough to store */
	image?: string;
	bytes?: number;
	fetchMs?: number;
	/** the server's suggested next fetch (X-Next-Wake-In), seconds */
	nextWakeInS?: number;
	/** battery icon colour drawn over the image ('green' | 'yellow' | 'red' | 'none') */
	battery?: string;
}

export interface ContentFailedData {
	url: string;
	/** HTTP status, or -1 for a transport error */
	status: number;
	error: string;
}

export interface StatusData {
	batteryMv?: number;
	batteryPercent?: number;
	/** ESP8266 frames: the chip's own supply rail (no battery gauge). */
	supplyMv?: number;
	vbus?: boolean;
	charging?: boolean;
	rssi?: number;
	freeHeap?: number;
	droppedLogs?: number;
	/** Sent once per wake: 'timer' for a deep-sleep wake, else the cold-boot reset reason. */
	wake?: string;
	/** Timer wakes since the last cold boot. */
	wakes?: number;
	connectMs?: number;
	/** Time awake when the report was made. */
	awakeMs?: number;
	/** How long the frame is about to sleep. */
	sleepS?: number;
	/** Timer wakes since the previous delivered status that couldn't get online, and the last reason. */
	missedWakes?: number;
	missedWhy?: string;
}

export interface LogData {
	level: 'E' | 'W' | 'I' | 'D' | 'V';
	tag: string;
	message: string;
}

export type FrameEvent =
	| (FrameBase & { type: 'boot'; data: BootData })
	| (FrameBase & { type: 'wifiConnected'; data: WifiData })
	| (FrameBase & { type: 'displayRefreshed'; data: RefreshData })
	| (FrameBase & { type: 'contentFailed'; data: ContentFailedData })
	| (FrameBase & { type: 'contentRecovered'; data: { url: string } })
	| (FrameBase & { type: 'firmwareUpdate'; data: FirmwareUpdateData })
	| (FrameBase & { type: 'firmwareRollback'; data: { failed: string; running: string } })
	| (FrameBase & { type: 'wakeDeadline'; data: WakeDeadlineData });

/** A wake that ran past its deadline: the frame put itself to sleep, and the next wake says where it was. */
export interface WakeDeadlineData {
	stage: string;
	detail?: string;
	awakeMs: number;
	freeHeap?: number;
	deadlineS?: number;
	fw?: string;
}

/** An over-the-air update attempt (docs/OTA_DESIGN.md). */
export interface FirmwareUpdateData {
	from: string;
	to: string;
	ok: boolean;
	error?: string;
	bytes?: number;
	ms?: number;
}

export type UserEvent =
	| (Base & { source: 'user'; type: 'renamed'; data: { name: string } })
	| (Base & { source: 'user'; type: 'contentUrlSet'; data: { url: string } })
	| (Base & { source: 'user'; type: 'removed' | 'restored'; data: Record<string, never> });

export type DomainEvent = FrameEvent | UserEvent;

export type TelemetryEvent =
	| (FrameBase & { type: 'status'; data: StatusData })
	| (FrameBase & { type: 'log'; data: LogData });

/* ------------------------------------------------------------------ parsing */

type Raw = Record<string, unknown>;

const isObj = (v: unknown): v is Raw => typeof v === 'object' && v !== null && !Array.isArray(v);
const isStr = (v: unknown): v is string => typeof v === 'string';
const isNum = (v: unknown): v is number => typeof v === 'number' && Number.isFinite(v);

/** Firestore Timestamp, a Date, or epoch millis → millis. */
export function toMillis(v: unknown): number | undefined {
	if (isNum(v)) return v;
	if (v instanceof Date) return v.getTime();
	if (isObj(v) && typeof (v as { toMillis?: unknown }).toMillis === 'function')
		return (v as { toMillis: () => number }).toMillis();
	return undefined;
}

function base(id: string, d: Raw): Base | null {
	const receivedAt = toMillis(d.receivedAt);
	if (d.schema !== SCHEMA || !isStr(d.frameId) || !isStr(d.actor) || receivedAt === undefined || !isObj(d.data))
		return null;
	const b: Base = { id, frameId: d.frameId, actor: d.actor, receivedAt };
	const ct = toMillis(d.clientTime);
	if (ct !== undefined) b.clientTime = ct;
	return b;
}

function frameBase(id: string, d: Raw): FrameBase | null {
	const b = base(id, d);
	if (!b || d.source !== 'frame' || !isStr(d.bootId) || !isNum(d.uptimeMs)) return null;
	return { ...b, source: 'frame', bootId: d.bootId, uptimeMs: d.uptimeMs };
}

/** Validate a document from the `events` collection; malformed events are dropped. */
export function parseDomainEvent(id: string, d: Raw): DomainEvent | null {
	const data = d.data as Raw;
	if (d.source === 'user') {
		const b = base(id, d);
		if (!b) return null;
		if (d.type === 'renamed' && isStr(data.name) && data.name.length > 0)
			return { ...b, source: 'user', type: 'renamed', data: { name: data.name } };
		if (d.type === 'contentUrlSet' && isStr(data.url))
			return { ...b, source: 'user', type: 'contentUrlSet', data: { url: data.url } };
		if (d.type === 'removed' || d.type === 'restored') return { ...b, source: 'user', type: d.type, data: {} };
		return null;
	}
	const b = frameBase(id, d);
	if (!b) return null;
	if (d.type === 'boot' && isStr(data.deviceId) && isStr(data.fw))
		return { ...b, type: 'boot', data: data as unknown as BootData };
	if (d.type === 'wifiConnected' && isStr(data.ssid) && isNum(data.rssi) && isStr(data.ip))
		return { ...b, type: 'wifiConnected', data: data as unknown as WifiData };
	if (d.type === 'displayRefreshed' && isStr(data.screen) && typeof data.ok === 'boolean' && isNum(data.durationMs))
		return { ...b, type: 'displayRefreshed', data: data as unknown as RefreshData };
	if (d.type === 'contentFailed' && isStr(data.url) && isNum(data.status) && isStr(data.error))
		return { ...b, type: 'contentFailed', data: data as unknown as ContentFailedData };
	if (d.type === 'contentRecovered' && isStr(data.url)) return { ...b, type: 'contentRecovered', data: { url: data.url } };
	if (d.type === 'firmwareUpdate' && isStr(data.from) && isStr(data.to) && typeof data.ok === 'boolean')
		return { ...b, type: 'firmwareUpdate', data: data as unknown as FirmwareUpdateData };
	if (d.type === 'firmwareRollback' && isStr(data.failed) && isStr(data.running))
		return { ...b, type: 'firmwareRollback', data: { failed: data.failed, running: data.running } };
	if (d.type === 'wakeDeadline' && isStr(data.stage) && isNum(data.awakeMs))
		return { ...b, type: 'wakeDeadline', data: data as unknown as WakeDeadlineData };
	return null;
}

/** Validate a document from the `telemetry` collection. */
export function parseTelemetry(id: string, d: Raw): TelemetryEvent | null {
	const b = frameBase(id, d);
	if (!b) return null;
	const data = d.data as Raw;
	if (d.type === 'status') return { ...b, type: 'status', data: data as StatusData };
	if (d.type === 'log' && isStr(data.level) && isStr(data.tag) && isStr(data.message))
		return { ...b, type: 'log', data: data as unknown as LogData };
	return null;
}

/** Total order: server receipt time, then id (stable across clients). */
export function compareEvents(a: Base, b: Base): number {
	return a.receivedAt - b.receivedAt || (a.id < b.id ? -1 : a.id > b.id ? 1 : 0);
}
