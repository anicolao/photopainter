<script lang="ts">
	import { resolve } from '$app/paths';
	let { children } = $props();
</script>

<header>
	<a href={resolve('/')} class="brand">PhotoPainter frames</a>
</header>
<main>
	{@render children()}
</main>

<style>
	:global(:root) {
		--fg: #1d1d1f; --mut: #6e6e73; --bg: #f5f5f7; --card: #fff; --line: #e5e5ea;
		--acc: #0a66c2; --ok: #1e7d32; --warn: #b26a00; --bad: #b3261e;
		font: 15px/1.45 -apple-system, system-ui, sans-serif; color: var(--fg); background: var(--bg);
	}
	:global(body) { margin: 0; }
	:global(.card) { background: var(--card); border-radius: 12px; padding: 14px 16px; box-shadow: 0 1px 2px #0001; }
	:global(.mut) { color: var(--mut); }
	:global(h2) { font-size: 13px; text-transform: uppercase; letter-spacing: .05em; color: var(--mut); margin: 0 0 8px; }
	:global(button) { font: inherit; padding: 7px 14px; border: 0; border-radius: 8px; background: var(--acc); color: #fff; cursor: pointer; }
	:global(button:disabled) { opacity: .5; cursor: default; }
	:global(input) { font: inherit; padding: 7px 10px; border: 1px solid #ccc; border-radius: 8px; }
	:global(.pill) { display: inline-block; padding: 1px 9px; border-radius: 99px; font-size: 12px; font-weight: 600; }
	:global(.online) { background: #e3f3e5; color: var(--ok); }
	:global(.quiet) { background: #fdf0db; color: var(--warn); }
	:global(.overdue) { background: #fbe4e2; color: var(--bad); }
	header { background: #fff; border-bottom: 1px solid var(--line); padding: 12px 20px; }
	.brand { font-weight: 700; font-size: 17px; color: var(--fg); text-decoration: none; }
	main { max-width: 1000px; margin: 0 auto; padding: 20px; }
</style>
