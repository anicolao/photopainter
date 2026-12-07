/**
 * Content URLs whose images are private (the frame authenticates and never
 * uploads them; see docs/GOOGLE_PHOTOS_DESIGN.md). Keep in step with the
 * firmware's CONFIG_PP_PRIVATE_CONTENT_URLS.
 */
export const PRIVATE_CONTENT_URLS = ['https://us-central1-hm-anicolao.cloudfunctions.net/photo'];

export function isPrivateContent(url: string | undefined): boolean {
	if (!url) return false;
	return PRIVATE_CONTENT_URLS.some((p) => url.startsWith(p) && ['', '?', '/'].includes(url.charAt(p.length)));
}
