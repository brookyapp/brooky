// Every ten minutes: how many more times GitHub has served each dmg and zip since the last look, added to
// the same daily totals. GitHub gives only a running total, with no days and no countries.
// The dmg is a first install (the page, GitHub or Homebrew); the zip is an update or install.sh.
// About a third of the looks get a 403: GitHub limits requests per address, and Cloudflare's are shared.
const REPOS = ['brookyapp/brooky', 'brookyapp/homebrew-tap'];
const day = (time) => new Intl.DateTimeFormat('en-CA', { timeZone: 'Europe/Kyiv' }).format(time);

async function look(repo, env) {
  const response = await fetch(`https://api.github.com/repos/${repo}/releases?per_page=100`, {
    headers: { 'User-Agent': 'brooky-counter', Accept: 'application/vnd.github+json' },
  });
  if (!response.ok) throw new Error(`${repo}: GitHub answered ${response.status}`);
  const { results } = await env.STATS.prepare('SELECT name, n FROM files WHERE name LIKE ?').bind(`${repo}/%`).all();
  const known = new Map(results.map((row) => [row.name, row.n])), changes = [];
  for (const release of await response.json()) for (const asset of release.assets) {
    const kind = asset.name.match(/^Brooky-.*\.(dmg|zip)$/)?.[1];
    if (!kind) continue;
    const name = `${repo}/${release.tag_name}/${asset.name}`, n = asset.download_count, before = known.get(name) ?? 0;
    if (n === before && known.has(name)) continue;
    changes.push(env.STATS.prepare(
      'INSERT INTO files (name, kind, n) VALUES (?, ?, ?) ON CONFLICT DO UPDATE SET n = excluded.n').bind(name, kind, n));
    // The first look at a repository only notes where its totals stand. A file uploaded again starts from 0.
    const more = n < before ? n : n - before;
    if (known.size && more) changes.push(env.STATS.prepare(
      'INSERT INTO hits (day, kind, detail, country, n) VALUES (?, ?, ?, ?, ?) ON CONFLICT DO UPDATE SET n = n + excluded.n',
    ).bind(day(Date.now()), kind, release.tag_name.replace(/^v/, ''), '??', more));
  }
  if (changes.length) await env.STATS.batch(changes);
}

export default {
  // A failed look loses nothing: the next one adds up what it missed.
  async scheduled(controller, env) {
    const looks = await Promise.allSettled(REPOS.map((repo) => look(repo, env)));
    const failed = looks.filter((one) => one.status === 'rejected').map((one) => one.reason);
    if (failed.length) throw new AggregateError(failed, failed.join('; '));
  },
};
