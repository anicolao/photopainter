<script lang="ts">
	import type { Reading } from './battery.ts';

	let { readings }: { readings: Reading[] } = $props();

	const W = 720, H = 220, AH = 70, L = 44, R = 52, T = 10, B = 22;
	const pw = W - L - R, ph = H - T - B;

	const t0 = $derived(readings.length ? readings[0].at : 0);
	const t1 = $derived(readings.length ? Math.max(readings[readings.length - 1].at, t0 + 60_000) : 1);
	const x = (t: number) => L + ((t - t0) / (t1 - t0)) * pw;

	const mvs = $derived(readings.flatMap((r) => (r.mv !== undefined ? [r.mv] : [])));
	const mvLo = $derived(mvs.length ? Math.floor((Math.min(...mvs) - 20) / 50) * 50 : 3300);
	const mvHi = $derived(mvs.length ? Math.ceil((Math.max(...mvs) + 20) / 50) * 50 : 4300);
	const yPct = (p: number) => T + ph - (p / 100) * ph;
	const yMv = (v: number) => T + ph - ((v - mvLo) / (mvHi - mvLo)) * ph;

	const path = (pts: [number, number][]) => pts.map(([a, b], i) => `${i ? 'L' : 'M'}${a.toFixed(1)},${b.toFixed(1)}`).join('');
	const pctPath = $derived(path(readings.filter((r) => r.percent !== undefined).map((r) => [x(r.at), yPct(r.percent!)])));
	const mvPath = $derived(path(readings.filter((r) => r.mv !== undefined).map((r) => [x(r.at), yMv(r.mv!)])));

	/** USB-powered stretches, shaded */
	const usb = $derived.by(() => {
		const spans: [number, number][] = [];
		for (let i = 0; i < readings.length; i++) {
			if (!readings[i].usb) continue;
			const start = i ? (readings[i - 1].at + readings[i].at) / 2 : readings[i].at;
			const end = i + 1 < readings.length ? (readings[i].at + readings[i + 1].at) / 2 : readings[i].at;
			const last = spans[spans.length - 1];
			if (last && Math.abs(last[1] - start) < 1) last[1] = end;
			else spans.push([start, end]);
		}
		return spans;
	});

	const awake = $derived(readings.filter((r) => r.awakeMs !== undefined && r.wake === 'timer'));
	const awakeMax = $derived(Math.max(30, ...awake.map((r) => r.awakeMs! / 1000)));

	const ticks = $derived.by(() => {
		const span = t1 - t0, hour = 3600_000;
		const step = span <= 3 * hour ? hour / 2 : span <= 12 * hour ? 2 * hour : span <= 48 * hour ? 6 * hour : 24 * hour;
		const out: number[] = [];
		for (let t = Math.ceil(t0 / step) * step; t <= t1; t += step) out.push(t);
		return out;
	});
	const label = (t: number) => {
		const d = new Date(t);
		return t1 - t0 > 36 * 3600_000
			? d.toLocaleDateString(undefined, { month: 'short', day: 'numeric' }) + ' ' + d.getHours() + 'h'
			: d.toLocaleTimeString(undefined, { hour: 'numeric', minute: '2-digit' });
	};
</script>

{#if readings.length < 2}
	<p class="mut">Not enough battery readings yet.</p>
{:else}
	<svg viewBox="0 0 {W} {H + AH}" role="img" aria-label="Battery percent and voltage over time">
		{#each usb as [a, b]}
			<rect x={x(a)} y={T} width={Math.max(1, x(b) - x(a))} height={ph} class="usb" />
		{/each}
		{#each [0, 25, 50, 75, 100] as p}
			<line x1={L} x2={L + pw} y1={yPct(p)} y2={yPct(p)} class="grid" />
			<text x={L - 6} y={yPct(p) + 4} class="axis pct" text-anchor="end">{p}%</text>
		{/each}
		{#each [0, 0.25, 0.5, 0.75, 1] as f}
			<text x={L + pw + 6} y={T + ph - f * ph + 4} class="axis mv">{((mvLo + f * (mvHi - mvLo)) / 1000).toFixed(2)} V</text>
		{/each}
		{#each ticks as t}
			<line x1={x(t)} x2={x(t)} y1={T} y2={T + ph} class="grid" />
			<text x={x(t)} y={H - 6} class="axis" text-anchor="middle">{label(t)}</text>
		{/each}
		<path d={mvPath} class="mvline" />
		<path d={pctPath} class="pctline" />

		<!-- time awake per timer wake -->
		<g transform="translate(0 {H})">
			<text x={L - 6} y={14} class="axis" text-anchor="end">{Math.round(awakeMax)} s</text>
			<text x={L - 6} y={AH - 8} class="axis" text-anchor="end">0</text>
			<line x1={L} x2={L + pw} y1={AH - 10} y2={AH - 10} class="grid" />
			{#each awake as r}
				{@const h = ((r.awakeMs! / 1000) / awakeMax) * (AH - 20)}
				<rect x={x(r.at) - 1} y={AH - 10 - h} width="2" height={h} class="awake">
					<title>{new Date(r.at).toLocaleTimeString()}: awake {(r.awakeMs! / 1000).toFixed(1)} s</title>
				</rect>
			{/each}
		</g>
	</svg>
	<p class="legend small">
		<span class="k pctline"></span> gauge % (left) <span class="k mvline"></span> voltage (right)
		<span class="k usb"></span> on USB <span class="k awake"></span> seconds awake per wake (below)
	</p>
{/if}

<style>
	svg { width: 100%; height: auto; display: block; }
	.grid { stroke: var(--line); stroke-width: 1; }
	.axis { font-size: 11px; fill: var(--mut); }
	.pctline { fill: none; stroke: #2563eb; stroke-width: 2; }
	.mvline { fill: none; stroke: #d97706; stroke-width: 1.5; }
	.usb { fill: #16a34a22; }
	.awake { fill: #64748b; }
	.legend { color: var(--mut); display: flex; gap: 6px 14px; flex-wrap: wrap; align-items: center; margin: 4px 0 0; }
	.k { display: inline-block; width: 14px; height: 4px; margin-right: 4px; vertical-align: middle; }
	.k.pctline { background: #2563eb; }
	.k.mvline { background: #d97706; }
	.k.usb { background: #16a34a44; height: 10px; }
	.k.awake { background: #64748b; width: 4px; height: 10px; }
	.small { font-size: 13px; }
</style>
