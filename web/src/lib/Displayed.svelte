<script lang="ts">
	import { imageUrl } from './firebase.ts';
	import { isPrivateContent } from './privacy.ts';

	/** Content-addressed image ID from a displayRefreshed event. */
	/** battery: the icon colour the frame drew over the image, if any. */
	/** width, height: the frame's panel (boot event's display); defaults to the 7.3" PhotoPainter. */
	/** url: the content URL the image came from; private content is never stored or previewed. */
	let { id, alt = 'What the frame displays', battery, width = 800, height = 480, url }:
		{ id: string; alt?: string; battery?: string; width?: number; height?: number; url?: string } = $props();
	const batteryColour: Record<string, string> = { green: 'rgb(0,140,40)', yellow: 'rgb(255,230,0)', red: 'rgb(200,0,0)' };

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
				else if (isPrivateContent(url)) problem = 'Private photo: shown only on the frame';
				else problem = 'Image not stored (too large)';
			},
			(e) => (problem = (e as Error).message)
		);
	});
</script>

<div class="panel" style="aspect-ratio: {width} / {height}">
	{#if src}
		<img {src} {alt} />
		{#if battery && batteryColour[battery]}
			<!-- same geometry as the firmware's overlay, in panel percentages -->
			<span class="bat" title="Battery icon: {battery}" style="--c: {batteryColour[battery]}"></span>
		{/if}
	{:else}
		<span class="mut">{problem || 'Loading image…'}</span>
	{/if}
</div>

<style>
	/* the panel's own aspect ratio, framed like the device */
	.panel { position: relative; background: #fff; border: 6px solid #2a2a2a; border-radius: 4px;
		display: grid; place-items: center; overflow: hidden; }
	/* absolute, so the image can't stretch the grid track and get clipped */
	img { position: absolute; inset: 0; width: 100%; height: 100%; object-fit: contain; display: block; }
	/* firmware: 40x20 at (744, 450), 3 px black outline, terminal on the right */
	.bat { position: absolute; left: calc(100% * 744 / 800); top: calc(100% * 450 / 480);
		width: calc(100% * 40 / 800); height: calc(100% * 20 / 480); box-sizing: border-box;
		border: 2px solid #000; background: var(--c); outline: 3px solid #fff; padding: 0; }
	.bat::after { content: ''; position: absolute; left: 100%; top: 30%; width: 10%; height: 40%; background: #000; }
	span:not(.bat) { font-size: 13px; padding: 8px; text-align: center; }
</style>
