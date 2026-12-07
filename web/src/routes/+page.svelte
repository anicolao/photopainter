<script lang="ts">
	import { resolve } from '$app/paths';
	import { live } from '#lib/live.svelte.ts';
	import { ago, health } from '#lib/health.ts';
	import { battery, displayed, isRemoved } from '#lib/projection.ts';
	import Displayed from '#lib/Displayed.svelte';

	live.start();
	let showRemoved = $state(false);
	const all = $derived([...live.frames.values()].sort((a, b) => a.name.localeCompare(b.name)));
	const removed = $derived(all.filter(isRemoved).length);
	const frames = $derived(showRemoved ? all : all.filter((f) => !isRemoved(f)));
</script>

<h1>Frames</h1>
{#if live.error}<p class="err">{live.error}</p>{/if}
{#if !live.loaded && !live.error}
	<p class="mut">Loading…</p>
{:else if frames.length === 0}
	<p class="mut">No frame has reported yet. Frames register themselves the first time they connect to Wi-Fi.</p>
{/if}

{#if removed}
	<p class="mut small"><label><input type="checkbox" bind:checked={showRemoved} /> Show {removed} removed frame{removed === 1 ? '' : 's'}</label></p>
{/if}

<div class="grid">
	{#each frames as f (f.frameId)}
		{@const h = health(f, live.now)}
		{@const bat = battery(f)}
		{@const shown = displayed(f)}
		<a class="card frame" href={`${resolve('/frame')}?id=${encodeURIComponent(f.frameId)}`}>
			<div class="top">
				<span class="name">{f.name}</span>
				<span class="pill {h}">{isRemoved(f) ? 'removed' : h}</span>
			</div>
			<div class="mut">Last seen {ago(f.lastSeen, live.now)}</div>
			{#if shown?.data.image}<div class="thumb"><Displayed id={shown.data.image} url={shown.data.url} battery={shown.data.battery} width={f.lastBoot?.data.display?.width} height={f.lastBoot?.data.display?.height} /></div>{/if}
			<dl>
				<dt>Firmware</dt><dd>{f.lastBoot?.data.fw ?? '—'}</dd>
				<dt>Battery</dt>
				<dd>
					{#if bat}{bat.percent !== undefined ? `${bat.percent}%` : ''}{bat.mv ? ` ${(bat.mv / 1000).toFixed(2)} V` : ''}{bat.charging ? ' ⚡' : ''}{:else}—{/if}
				</dd>
				<dt>Wi-Fi</dt><dd>{f.wifi ? `${f.wifi.data.ssid} (${f.wifi.data.rssi} dBm)` : '—'}</dd>
				<dt>Content</dt><dd class="url">{f.contentUrl || 'not configured'}</dd>
			</dl>
			{#if f.contentError}<div class="lasterr">⚠ Content: {f.contentError.data.error}</div>{/if}
			{#if f.lastError}<div class="lasterr">⚠ {f.lastError.message}</div>{/if}
		</a>
	{/each}
</div>

<p class="mut foot">
	State on this page is computed from the frames' event log. All signed-in visitors see the same data.
</p>

<style>
	h1 { font-size: 22px; margin: 0 0 14px; }
	.grid { display: grid; grid-template-columns: repeat(auto-fill, minmax(290px, 1fr)); gap: 14px; }
	.frame { color: inherit; text-decoration: none; display: block; }
	.frame:hover { box-shadow: 0 2px 8px #0002; }
	.top { display: flex; justify-content: space-between; align-items: center; gap: 8px; }
	.name { font-weight: 700; font-size: 17px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
	dl { display: grid; grid-template-columns: auto 1fr; gap: 2px 12px; margin: 10px 0 0; font-size: 14px; }
	dt { color: var(--mut); }
	dd { margin: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
	.thumb { margin-top: 10px; }
	.lasterr { margin-top: 8px; font-size: 13px; color: var(--bad); overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
	.err { color: var(--bad); }
	.foot { margin-top: 24px; font-size: 13px; }
</style>
