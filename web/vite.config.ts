import adapter from '@sveltejs/adapter-static';
import { sveltekit } from '@sveltejs/kit/vite';
import { defineConfig } from 'vite';

// Served from https://anicolao.github.io/photopainter/ (PR previews: BASE_PATH=/photopainter/prN)
const base = (process.env.BASE_PATH ?? (process.env.NODE_ENV === 'production' ? '/photopainter' : '')) as '' | `/${string}`;

export default defineConfig({
	plugins: [
		sveltekit({
			adapter: adapter({ pages: 'build', assets: 'build', fallback: '404.html' }),
			paths: { base }
		})
	]
});
