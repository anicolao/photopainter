/**
 * Which frames may fetch private photos, and how each shows them.
 *
 * Frame IDs are the frames' Firebase anonymous UIDs in the photopainter
 * project (they also appear on the admin site, so they are not secret). The
 * album link itself is a secret (Secret Manager: GPHOTOS_ALBUM_URL) and never
 * appears here.
 */

export interface FrameConfig {
	name: string;
	width: number; // native framebuffer
	height: number;
	/** the panel's inks and colour codes (dither.ts PANELS) */
	panel: 'spectra6' | 'acep7';
	/** how the frame hangs; portrait on a portrait-native panel needs no rotation */
	orientation: 'portrait' | 'landscape';
	tz: string;
	/** how long each photo stays up */
	periodMs: number;
	/** rotate through this many of the most recently added photos */
	recent: number;
	/** every Nth photo shown is an old one (taken about a year or more ago, near today's date) */
	oldEvery: number;
	/** local hours during which the photo changes; it stays put overnight */
	dayStartHour: number;
	dayEndHour: number;
}

export const PHOTOS_PROJECT = 'photopainter-anicolao'; // frames' identities live here

export const FRAMES: Record<string, FrameConfig> = {
	// XIAO ESP32S3 + 13.3" Spectra 6 HAT+, hung portrait
	'0mDOTPvivvdTIdx53ujzOjSnilg2': {
		name: '13.3" Spectra 6 (XIAO)',
		width: 1200,
		height: 1600,
		panel: 'spectra6',
		orientation: 'portrait',
		tz: 'America/Toronto',
		periodMs: 3 * 3600 * 1000,
		recent: 30,
		oldEvery: 100,
		dayStartHour: 7,
		dayEndHour: 22
	},
	// XIAO ESP32S3 + 5.65" ACeP 7-colour HAT (F), hung landscape
	MBXPk4FQXCXsWqBlL88ASqFDPE03: {
		name: 'Cottage',
		width: 600,
		height: 448,
		panel: 'acep7',
		orientation: 'landscape',
		tz: 'America/Toronto',
		periodMs: 3 * 3600 * 1000,
		recent: 30,
		oldEvery: 100,
		dayStartHour: 7,
		dayEndHour: 22
	}
};

/** Private bucket for the album manifest, rotation state and dithered PNGs. */
export const BUCKET_SUFFIX = '-frame-photos';
export const BUCKET_LOCATION = 'US-CENTRAL1';

/** Bumped whenever image preparation changes, so cached PNGs are remade. */
export const PREP_VERSION = 1;
