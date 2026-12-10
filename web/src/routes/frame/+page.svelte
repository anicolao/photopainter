<script lang="ts">
	import { page } from '$app/state';
	import { resolve } from '$app/paths';
	import { live } from '#lib/live.svelte.ts';
	import { ago, health } from '#lib/health.ts';
	import { battery, displayed, isRemoved } from '#lib/projection.ts';
	import Displayed from '#lib/Displayed.svelte';
	import BatteryChart from '#lib/BatteryChart.svelte';
	import { drain, readings } from '#lib/battery.ts';
	import { appendUserEvent, watchFrameTelemetry } from '#lib/firebase.ts';
	import type { DomainEvent, TelemetryEvent } from '#lib/events.ts';

	live.start();
	const id = $derived(page.url.searchParams.get('id') ?? '');
	const f = $derived(live.frames.get(id));
	const history = $derived(live.events.filter((e) => e.frameId === id).toReversed());

	let telemetry = $state<TelemetryEvent[]>([]);
	let showInfo = $state(false);
	$effect(() => {
		if (!id) return;
		return watchFrameTelemetry(id, 1000, (t, err) => {
			if (!err) telemetry = t;
		});
	});
	const power = $derived(readings(telemetry));
	const est = $derived(drain(power));
	const hrs = (h: number) => (h >= 48 ? `${(h / 24).toFixed(1)} days` : `${h.toFixed(1)} h`);
	const logs = $derived(telemetry.filter((t) => t.type === 'log' && (showInfo || t.data.level !== 'I')));

	let name = $state('');
	let url = $state('');
	let busy = $state('');
	let msg = $state('');
	// seed the form fields once the frame is known
	let seeded = '';
	$effect(() => {
		if (f && seeded !== f.frameId) {
			seeded = f.frameId;
			name = f.name;
			url = f.contentUrl;
		}
	});

	async function setRemoved(remove: boolean) {
		if (remove && !confirm(`Remove "${f?.name}" from the list? It comes back by itself if the frame reports again.`)) return;
		busy = remove ? 'removed' : 'restored';
		msg = '';
		try {
			await appendUserEvent(id, remove ? 'removed' : 'restored', {});
		} catch (e) {
			msg = (e as Error).message;
		}
		busy = '';
	}

	async function save(kind: 'renamed' | 'contentUrlSet') {
		busy = kind;
		msg = '';
		try {
			if (kind === 'renamed') await appendUserEvent(id, 'renamed', { name: name.trim() });
			else await appendUserEvent(id, 'contentUrlSet', { url: url.trim() });
		} catch (e) {
			msg = (e as Error).message;
		}
		busy = '';
	}

	const validUrl = $derived(url.trim() === '' || /^https?:\/\/.+/.test(url.trim()));
	const fmt = (ms: number) => new Date(ms).toLocaleString();

	function describe(e: DomainEvent): string {
		return describeKnown(e) ?? e.type;
	}

	function describeKnown(e: DomainEvent): string | undefined {
		switch (e.type) {
			case 'boot':
				return `Booted firmware ${e.data.fw}${e.data.resetReason ? ` (reset: ${e.data.resetReason})` : ''}${e.data.batteryPercent !== undefined ? `, battery ${e.data.batteryPercent}%` : ''}${e.data.pmicKept === false ? ' — power chip had lost power (battery cut off)' : e.data.pmicKept ? ` — power chip kept power; frame was ${e.data.pmicPrev ?? 'unknown'}` : ''}${e.data.crash ? ` — previous run crashed in task ${e.data.crash.task} at ${e.data.crash.pc} (backtrace ${e.data.crash.backtrace}; firmware ELF ${e.data.crash.elf ?? '?'})` : ''}`;
			case 'wifiConnected':
				return `Joined ${e.data.ssid} as ${e.data.ip}, ${e.data.rssi} dBm${e.data.connectMs ? `, in ${(e.data.connectMs / 1000).toFixed(1)} s` : ''}`;
			case 'displayRefreshed':
				if (e.data.screen === 'content')
					return `${e.data.ok ? 'Showed' : 'Failed to show'} new content${e.data.bytes ? ` (${(e.data.bytes / 1024).toFixed(1)} KB PNG` : ' ('}${e.data.fetchMs ? `, fetched in ${(e.data.fetchMs / 1000).toFixed(1)} s` : ''}; refresh ${(e.data.durationMs / 1000).toFixed(1)} s)`;
				return `${e.data.ok ? 'Showed' : 'Failed to show'} ${e.data.screen} screen (${(e.data.durationMs / 1000).toFixed(1)} s)`;
			case 'contentFailed':
				return `Content problem: ${e.data.error}`;
			case 'contentRecovered':
				return 'Content fetching works again';
			case 'firmwareUpdate':
				return e.data.ok
					? `Installed firmware ${e.data.to} over the air (was ${e.data.from}${e.data.ms ? `; ${(e.data.ms / 1000).toFixed(1)} s` : ''})`
					: `Firmware update ${e.data.from} → ${e.data.to} failed: ${e.data.error ?? 'unknown error'}`;
			case 'firmwareRollback':
				return `Firmware ${e.data.failed} didn't start properly; went back to ${e.data.running}`;
			case 'wakeDeadline':
				return `A wake got stuck at “${e.data.stage}”${e.data.detail ? ` (${e.data.detail})` : ''} and was cut off after ${(e.data.awakeMs / 1000).toFixed(0)} s${e.data.freeHeap !== undefined ? `; ${e.data.freeHeap} bytes free` : ''}${e.data.fw ? `; firmware ${e.data.fw}` : ''}`;
			case 'renamed':
				return `Renamed to “${e.data.name}”`;
			case 'contentUrlSet':
				return e.data.url ? `Content URL set to ${e.data.url}` : 'Content URL cleared';
		}
	}
</script>

<p><a href={resolve('/')}>← All frames</a></p>

{#if !live.loaded}
	<p class="mut">Loading…</p>
{:else if !f}
	<p>No frame with ID <code>{id}</code> has reported.</p>
{:else}
	{@const h = health(f, live.now)}
	{@const bat = battery(f)}
	{@const shown = displayed(f)}
	<div class="head">
		<h1>{f.name}</h1>
		<span class="pill {h}">{h}</span>
		{#if isRemoved(f)}<span class="pill removed">removed</span>{/if}
	</div>
	<p class="mut">
		Last seen {ago(f.lastSeen, live.now)} · {f.boots} boot{f.boots === 1 ? '' : 's'} · device {f.deviceId} · ID <code>{f.frameId}</code>
	</p>

	<section class="card">
		<h2>Displaying</h2>
		{#if shown?.data.image}
			<div class="shown"><Displayed id={shown.data.image} url={shown.data.url} battery={shown.data.battery} width={f.lastBoot?.data.display?.width} height={f.lastBoot?.data.display?.height} /></div>
			<p class="mut small">
				Since {fmt(shown.at)} ({ago(shown.at, live.now)}){#if shown.data.nextWakeInS} · server asked for a re-check after {Math.round(shown.data.nextWakeInS / 60)} min{/if}
				<br /><span class="url">{shown.data.url}</span>
			</p>
		{:else if f.lastRefresh}
			<p class="mut">The {f.lastRefresh.data.screen} screen{f.lastRefresh.data.screen === 'content' ? ' (image not stored)' : ''}.</p>
		{:else}
			<p class="mut">Unknown.</p>
		{/if}
		{#if f.contentError}
			<p class="bad">⚠ {f.contentError.data.error} <span class="mut">({ago(f.contentError.at, live.now)})</span></p>
		{/if}
	</section>

	<div class="cols">
		<section class="card">
			<h2>Settings</h2>
			<label for="name">Name</label>
			<div class="row">
				<input id="name" bind:value={name} maxlength="64" />
				<button disabled={!name.trim() || name.trim() === f.name || busy !== ''} onclick={() => save('renamed')}>Rename</button>
			</div>
			<label for="url">Image content URL</label>
			<div class="row">
				<input id="url" bind:value={url} maxlength="2048" placeholder="https://…" />
				<button disabled={!validUrl || url.trim() === f.contentUrl || busy !== ''} onclick={() => save('contentUrlSet')}>Save</button>
			</div>
			{#if !validUrl}<p class="bad">Must start with http:// or https://</p>{/if}
			{#if msg}<p class="bad">{msg}</p>{/if}
			<div class="row remove">
				{#if isRemoved(f)}
					<span class="mut small">Hidden from the frame list since {fmt(f.removedAt ?? 0)}.</span>
					<button disabled={busy !== ''} onclick={() => setRemoved(false)}>Restore to list</button>
				{:else}
					<button class="danger" disabled={busy !== ''} onclick={() => setRemoved(true)}>Remove from list</button>
				{/if}
			</div>
			<p class="mut small">
				{#if f.lastBoot?.data.display?.palette === 'bwr'}
					A PNG of exactly {f.lastBoot.data.display.width}×{f.lastBoot.data.display.height} in black, white and red, 1 or 2 bits per pixel and
					compressed with a small zlib window (this frame has little RAM): the
					<a href="https://anicolao.github.io/hm/">hm chart</a> with <code>target=bwr42</code>.
				{:else if f.lastBoot?.data.display?.palette === 'acep7'}
					Any PNG, JPEG or BMP: an indexed PNG of exactly {f.lastBoot.data.display.width}×{f.lastBoot.data.display.height}
					whose palette entries are the panel's colour codes is shown as is (the
					<a href="https://anicolao.github.io/hm/">hm chart</a> with <code>target=acep565</code>); anything else is
					fitted to the panel and dithered to its seven colours.
				{:else}
					A PNG of exactly {f.lastBoot?.data.display?.width ?? 800}×{f.lastBoot?.data.display?.height ?? 480} using the panel's colours (an indexed
					image, e.g. the <a href="https://anicolao.github.io/hm/">hm chart</a>).
				{/if}
				The frame picks up a change within 5 minutes, or sooner if the server's <code>X-Next-Wake-In</code> says so.
			</p>
		</section>

		<section class="card">
			<h2>Status</h2>
			<dl>
				<dt>Firmware</dt><dd>{f.lastBoot?.data.fw ?? '—'} {f.lastBoot?.data.idf ? `(${/^v?\d/.test(f.lastBoot.data.idf) ? 'IDF ' : ''}${f.lastBoot.data.idf})` : ''}</dd>
				<dt>Last boot</dt><dd>{f.lastBoot ? `${fmt(f.lastBoot.at)} — ${f.lastBoot.data.resetReason ?? ''}` : '—'}</dd>
				<dt>Battery</dt>
				<dd>{#if bat?.supplyOnly}supply {bat.mv ? `${(bat.mv / 1000).toFixed(2)} V` : '?'} <span class="mut">(chip's 3.3 V rail; drops only when the battery is nearly flat · {ago(bat.at, live.now)})</span>{:else if bat}{bat.percent ?? '?'}% · {bat.mv ? `${(bat.mv / 1000).toFixed(2)} V` : '?'} · {bat.vbus ? (bat.charging ? 'USB, charging' : 'USB') : 'on battery'} <span class="mut">({ago(bat.at, live.now)})</span>{:else}—{/if}</dd>
				<dt>Wi-Fi</dt><dd>{f.wifi ? `${f.wifi.data.ssid}, ${f.wifi.data.ip}, ${f.wifi.data.rssi} dBm` : '—'}</dd>
				<dt>Display</dt><dd>{f.lastRefresh ? `${f.lastRefresh.data.screen} (${f.lastRefresh.data.ok ? 'ok' : 'failed'}) ${ago(f.lastRefresh.at, live.now)}` : '—'}</dd>
				<dt>Sleep cycle</dt>
				<dd>{#if f.lastStatus?.data.sleepS}{f.lastStatus.data.wake === 'timer' ? `timer wake #${f.lastStatus.data.wakes}` : `cold boot (${f.lastStatus.data.wake})`}: awake {((f.lastStatus.data.awakeMs ?? 0) / 1000).toFixed(0)} s, then sleeping {Math.round(f.lastStatus.data.sleepS / 60)} min — next report due {new Date(f.lastStatus.at + f.lastStatus.data.sleepS * 1000).toLocaleTimeString()}{:else}always on{/if}{#if f.lastStatus?.data.missedWakes} <span class="miss">— {f.lastStatus.data.missedWakes} wake{f.lastStatus.data.missedWakes > 1 ? 's' : ''} before this couldn't get online ({f.lastStatus.data.missedWhy})</span>{/if}</dd>
				<dt>Heap free</dt><dd>{f.lastStatus?.data.freeHeap ? `${Math.round(f.lastStatus.data.freeHeap / 1024)} KiB` : '—'}</dd>
			</dl>
		</section>
	</div>

	{#if power.length}
	<section class="card">
		<h2>Battery &amp; power</h2>
		<BatteryChart readings={power} />
		{#if est}
			<dl class="est">
				<dt>On battery since</dt>
				<dd>{fmt(est.from)} — {est.readings} readings, {est.wakes} timer wakes{#if est.meanCycleS}, one every {(est.meanCycleS / 60).toFixed(1)} min{/if}</dd>
				<dt>Used so far</dt>
				<dd>{est.percentUsed !== undefined ? `${est.percentUsed}% of gauge` : '—'} over {hrs((est.to - est.from) / 3600_000)}</dd>
				<dt>Drain rate</dt>
				<dd>
					{#if est.percentPerHour !== undefined}
						{(-est.percentPerHour).toFixed(2)} %/h{#if est.mvPerHour !== undefined} · {(-est.mvPerHour).toFixed(1)} mV/h{/if}
					{:else}needs at least 30 minutes on battery{/if}
				</dd>
				<dt>Per wake cycle</dt>
				<dd>{est.percentPerWake !== undefined ? `${(-est.percentPerWake).toFixed(3)} % per ${est.meanCycleS ? (est.meanCycleS / 60).toFixed(1) : '?'}-min cycle (sleep + ${est.meanAwakeS?.toFixed(0) ?? '?'} s awake)` : '—'}</dd>
				<dt>Projected</dt>
				<dd>{est.hoursToEmpty !== undefined ? `empty in ~${hrs(est.hoursToEmpty)} at this rate` : '—'}</dd>
			</dl>
			<p class="mut small">
				A straight-line fit through the gauge readings since the frame was last unplugged. The gauge moves in 1%
				steps, so early estimates are rough; the voltage slope settles sooner but isn't linear in charge.
			</p>
		{:else if power.length}
			<p class="mut small">On USB power: unplug the frame to measure drain.</p>
		{/if}
	</section>
	{/if}

	<section class="card">
		<h2>Event history</h2>
		<table>
			<tbody>
				{#each history as e (e.id)}
					<tr>
						<td class="when mut">{fmt(e.receivedAt)}</td>
						<td class="src {e.source}">{e.source}</td>
						<td>{describe(e)}</td>
					</tr>
				{/each}
			</tbody>
		</table>
	</section>

	<section class="card">
		<div class="loghead">
			<h2>Log (from the latest 1000 telemetry records)</h2>
			<label class="small"><input type="checkbox" bind:checked={showInfo} /> include info</label>
		</div>
		{#if logs.length === 0}<p class="mut">Nothing logged.</p>{/if}
		<table class="log">
			<tbody>
				{#each logs as t (t.id)}
					{#if t.type === 'log'}
						<tr class="lvl{t.data.level}">
							<td class="when mut">{fmt(t.receivedAt)}</td>
							<td>{t.data.level}</td>
							<td class="mut">{t.data.tag}</td>
							<td class="msg">{t.data.message}</td>
						</tr>
					{/if}
				{/each}
			</tbody>
		</table>
	</section>
{/if}

<style>
	.est { margin-top: 10px; }
	.shown { max-width: 640px; margin-bottom: 8px; }
	.url { word-break: break-all; }
	.head { display: flex; align-items: center; gap: 12px; }
	h1 { font-size: 24px; margin: 0; }
	code { font-size: 12px; }
	.cols { display: grid; grid-template-columns: repeat(auto-fit, minmax(330px, 1fr)); gap: 14px; margin-bottom: 14px; }
	section.card { margin-bottom: 14px; }
	.remove { margin-top: 14px; align-items: center; justify-content: space-between; }
	.danger { color: var(--bad); }
	.pill.removed { background: #ddd; color: #444; }
	label { display: block; font-size: 13px; color: var(--mut); margin: 10px 0 4px; }
	.row { display: flex; gap: 8px; }
	.row input { flex: 1; min-width: 0; }
	.bad { color: var(--bad); font-size: 13px; }
	.miss { color: var(--bad); }
	.small { font-size: 13px; }
	dl { display: grid; grid-template-columns: auto 1fr; gap: 4px 12px; margin: 0; font-size: 14px; }
	dt { color: var(--mut); }
	dd { margin: 0; }
	table { width: 100%; border-collapse: collapse; font-size: 13.5px; }
	td { padding: 5px 6px; border-top: 1px solid var(--line); vertical-align: top; }
	.when { white-space: nowrap; width: 1%; }
	.src { font-size: 12px; font-weight: 600; width: 1%; }
	.src.user { color: var(--acc); }
	.log td { font-family: ui-monospace, Menlo, monospace; font-size: 12.5px; }
	.msg { word-break: break-word; }
	.lvlE td { color: var(--bad); }
	.lvlW td { color: var(--warn); }
	.loghead { display: flex; justify-content: space-between; align-items: baseline; }
	.loghead label { margin: 0; display: flex; gap: 6px; align-items: center; }
</style>
