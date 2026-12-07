// Publish web/build to the gh-pages branch (GitHub Pages serves its root).
// Usage (from web/): npm run build && npm run deploy:pages
import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import { execFileSync } from 'node:child_process';

const root = path.resolve(path.dirname(new URL(import.meta.url).pathname), '..');
const dist = path.join(root, 'web/build');
if (!fs.existsSync(path.join(dist, 'index.html'))) throw new Error('Run npm run build first.');
const git = (args, opts = {}) => execFileSync('git', args, { encoding: 'utf8', cwd: root, ...opts }).trim();
const source = git(['rev-parse', 'HEAD']);
const dirty = git(['status', '--porcelain', '--', 'web', 'firebase']) !== '';
const remote = git(['remote', 'get-url', 'origin']);
if (!/github\.com[/:]anicolao\/photopainter(\.git)?$/.test(remote)) throw new Error(`Unexpected deploy repository ${remote}`);

const temp = fs.mkdtempSync(path.join(os.tmpdir(), 'photopainter-pages-'));
try {
	const g = (args, opts = {}) => execFileSync('git', args, { cwd: temp, stdio: 'pipe', ...opts });
	g(['init', '-q', '-b', 'gh-pages']);
	g(['remote', 'add', 'origin', remote]);
	let exists = true;
	try { g(['fetch', '--depth=1', 'origin', 'gh-pages']); } catch (e) {
		if (!String(e.stderr).includes("couldn't find remote ref")) throw e;
		exists = false;
	}
	if (exists) g(['reset', '--hard', 'FETCH_HEAD']);
	// keep the PR previews (pr<N>/, managed by .github/workflows/pages.yml) and the
	// firmware releases (firmware/, managed by tools/release-fw.sh)
	for (const name of fs.readdirSync(temp)) if (name !== '.git' && name !== 'firmware' && !/^pr\d+$/.test(name)) fs.rmSync(path.join(temp, name), { recursive: true, force: true });
	fs.cpSync(dist, temp, { recursive: true });
	fs.writeFileSync(path.join(temp, '.nojekyll'), '');
	fs.writeFileSync(path.join(temp, 'version.json'),
		JSON.stringify({ sourceCommit: source, dirty, builtAt: new Date().toISOString() }) + '\n');
	g(['add', '.']);
	g(['commit', '-q', '--allow-empty', '-m', `Deploy admin site from ${source.slice(0, 7)}${dirty ? ' (dirty)' : ''}`]);
	g(['push', '-q', 'origin', 'HEAD:gh-pages'], { stdio: 'inherit' });
	console.log('Published to gh-pages; GitHub Pages performs the final deployment.');
} finally {
	fs.rmSync(temp, { recursive: true, force: true });
}
