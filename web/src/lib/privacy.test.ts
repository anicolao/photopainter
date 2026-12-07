import { describe, expect, it } from 'vitest';
import { isPrivateContent } from './privacy.ts';

describe('private content', () => {
	it('recognises the photo endpoint and nothing else', () => {
		expect(isPrivateContent('https://us-central1-hm-anicolao.cloudfunctions.net/photo')).toBe(true);
		expect(isPrivateContent('https://us-central1-hm-anicolao.cloudfunctions.net/photo?x=1')).toBe(true);
		expect(isPrivateContent('https://us-central1-hm-anicolao.cloudfunctions.net/photos')).toBe(false);
		expect(isPrivateContent('https://us-central1-hm-anicolao.cloudfunctions.net/chart?target=spectra6')).toBe(false);
		expect(isPrivateContent(undefined)).toBe(false);
	});
});
