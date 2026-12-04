<script lang="ts">
	import { imageUrl } from './firebase.ts';

	/** Content-addressed image ID from a displayRefreshed event. */
	let { id, alt = 'What the frame displays' }: { id: string; alt?: string } = $props();

	let src = $state<string | null>(null);
	let problem = $state('');
	$effect(() => {
		const want = id;
		src = null;
		problem = '';
		imageUrl(want).then(
			(u) => {
				if (want !== id) return;
				if (u) src = u;
				else problem = 'Image not stored (too large)';
			},
			(e) => (problem = (e as Error).message)
		);
	});
</script>

<div class="panel">
	{#if src}
		<img {src} {alt} />
	{:else}
		<span class="mut">{problem || 'Loading image…'}</span>
	{/if}
</div>

<style>
	/* the panel's own aspect ratio, framed like the device */
	.panel { aspect-ratio: 800 / 480; background: #fff; border: 6px solid #2a2a2a; border-radius: 4px;
		display: grid; place-items: center; overflow: hidden; }
	img { width: 100%; height: 100%; object-fit: contain; image-rendering: pixelated; display: block; }
	span { font-size: 13px; padding: 8px; text-align: center; }
</style>
