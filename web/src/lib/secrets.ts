/**
 * Secrets for a frame, encrypted in the browser to the frame's key so the
 * registry only ever holds ciphertext (docs/FRAME_OWNERSHIP_DESIGN.md).
 *
 * ECDH P-256 with an ephemeral key, HKDF-SHA256 (salt = the ephemeral public
 * key, info = "pp-secret-v1|<frameId>|<origin>|<name>"), AES-256-GCM (tag
 * appended). The firmware's owner.c undoes exactly this.
 */

export interface SecretSet {
	origin: string;
	name: string;
	epk: string; // ephemeral public key, uncompressed point, base64
	iv: string; // 12 bytes, base64
	ct: string; // ciphertext + 16-byte tag, base64
}

const b64 = (b: ArrayBuffer | Uint8Array) => {
	const u = b instanceof Uint8Array ? b : new Uint8Array(b);
	let s = '';
	for (const x of u) s += String.fromCharCode(x);
	return btoa(s);
};
const unb64 = (s: string) => Uint8Array.from(atob(s), (c) => c.charCodeAt(0));

/** scheme://host[:port] of a URL, as the frame matches it. */
export function originOf(url: string): string {
	const u = new URL(url);
	return `${u.protocol}//${u.host}`;
}

export const SECRET_NAME = /^[a-z0-9-]{1,32}$/;

export async function encryptSecret(frameId: string, encKey: string, origin: string, name: string, value: string): Promise<SecretSet> {
	if (!SECRET_NAME.test(name)) throw new Error('secret names are lower-case letters, digits and dashes');
	const subtle = globalThis.crypto.subtle;
	const framePub = await subtle.importKey('raw', unb64(encKey), { name: 'ECDH', namedCurve: 'P-256' }, false, []);
	const eph = (await subtle.generateKey({ name: 'ECDH', namedCurve: 'P-256' }, true, ['deriveBits'])) as CryptoKeyPair;
	const epk = new Uint8Array(await subtle.exportKey('raw', eph.publicKey));
	const z = await subtle.deriveBits({ name: 'ECDH', public: framePub }, eph.privateKey, 256);
	const hkdf = await subtle.importKey('raw', z, 'HKDF', false, ['deriveKey']);
	const info = new TextEncoder().encode(`pp-secret-v1|${frameId}|${origin}|${name}`);
	const key = await subtle.deriveKey({ name: 'HKDF', hash: 'SHA-256', salt: epk, info }, hkdf, { name: 'AES-GCM', length: 256 }, false, ['encrypt']);
	const iv = globalThis.crypto.getRandomValues(new Uint8Array(12));
	const ct = await subtle.encrypt({ name: 'AES-GCM', iv }, key, new TextEncoder().encode(value));
	return { origin, name, epk: b64(epk), iv: b64(iv), ct: b64(ct) };
}
