// Counts visits, clicks on Download, Terminal installs and update checks: only totals per day, no
// addresses or identifiers. The page and install.sh send theirs to POST /hit and never wait for the answer.
// Brooky looks for updates at /appcast.xml (SPARKLE_FEED_URL in App/Brooky.xcconfig), which sends it on to
// the site. That address is in every installed copy after 0.1.1, so it must keep working.
// Grafana reads the totals at STATS_PATH?by=day|detail|country|total&kind=dmg,terminal&from=<ms>&to=<ms>
// (kind=zip,-terminal subtracts). STATS_PATH is a secret of the Pages project and not in this repository.
const SITE = 'https://brookyapp.github.io';
const FIRST_DAY = '2026-12-23';
const BOTS = /bot|crawl|spider|slurp|preview|externalhit|monitor|headless|curl|wget|python|node|go-http/i;
const day = (time) => new Intl.DateTimeFormat('en-CA', { timeZone: 'Europe/Kyiv' }).format(time);

// Where a visit came from. The page sends the referrer's host and utm_source.
function source(data, agent) {
  const tag = (data.get('utm') || '').toLowerCase().replace(/[^a-z0-9._-]/g, '').slice(0, 40);
  if (tag) return tag;
  const host = (data.get('from') || '').toLowerCase().replace(/[^a-z0-9.-]/g, '').slice(0, 60);
  // The Threads and Instagram apps often leave the referrer out.
  if (!host) return /Barcelona/.test(agent) ? 'threads.com' : /Instagram/.test(agent) ? 'instagram.com' : 'direct';
  return host.replace(/^(www|l|lm|m|out)\./, '').replace(/^threads\.net$/, 'threads.com');
}

// [kind, detail] of a signal worth counting.
export function classify(headers, data) {
  const agent = headers.get('User-Agent') || '', kind = data.get('kind');
  const version = /^\d[\d.]{0,11}$/.test(data.get('version')) ? data.get('version') : null;
  if (kind === 'terminal') return /^curl/.test(agent) && version ? [kind, version] : null;
  if (headers.get('Origin') !== SITE || !agent || BOTS.test(agent)) return null;
  if (kind === 'click') return version && [kind, version];
  return kind === 'visit' ? [kind, source(data, agent)] : null;
}

// The version of Brooky that looks for updates.
export function check(headers) {
  const version = (headers.get('User-Agent') || '').match(/^Brooky\/(\d[\d.]{0,11}) Sparkle\//)?.[1];
  return version ? ['check', version] : null;
}

async function count(request, env) {
  try {
    const hit = request.method === 'POST'
      ? classify(request.headers, new URLSearchParams((await request.text()).slice(0, 500)))
      : check(request.headers);
    if (hit) await env.STATS.prepare(
      'INSERT INTO hits (day, kind, detail, country, n) VALUES (?, ?, ?, ?, 1) ON CONFLICT DO UPDATE SET n = n + 1',
    ).bind(day(Date.now()), ...hit, request.cf?.country || '??').run();
  } catch (error) { console.error('counter', error); }
  return new Response(null, { status: 204 });
}

async function stats(url, env) {
  const by = url.searchParams.get('by') || 'day';
  const kinds = (url.searchParams.get('kind') || 'visit').split(',');
  // Everything GitHub has counted since the first release.
  if (by === 'total') {
    const { results } = await env.STATS.prepare(
      `SELECT SUM(n) AS n FROM files WHERE kind IN (${kinds.map(() => '?')})`).bind(...kinds).all();
    return Response.json(results);
  }
  if (!['day', 'detail', 'country'].includes(by)) return new Response('by?', { status: 400 });
  const less = kinds.filter((kind) => kind[0] === '-').map((kind) => kind.slice(1));
  const all = kinds.map((kind) => kind.replace(/^-/, ''));
  const to = Math.min(Number(url.searchParams.get('to')) || Date.now(), Date.now());
  const from = Number(url.searchParams.get('from')) || to - 30 * 864e5;
  const { results } = await env.STATS.prepare(
    `SELECT name, total AS n FROM (SELECT ${by} AS name, SUM(CASE WHEN kind IN (${less.map(() => '?')}) THEN -n ELSE n END) AS total
     FROM hits WHERE day BETWEEN ? AND ? AND kind IN (${all.map(() => '?')}) GROUP BY 1) WHERE total > 0 ORDER BY total DESC`,
  ).bind(...less, day(from), day(to), ...all).all();
  if (by !== 'day') return Response.json(results);
  // Every day of the period, empty ones too, so that the chart shows zeros and not gaps.
  const totals = new Map(results.map((row) => [row.name, row.n])), days = [];
  for (let t = Math.max(Date.parse(day(from)), Date.parse(FIRST_DAY)); t <= Date.parse(day(to)); t += 864e5) {
    const name = new Date(t).toISOString().slice(0, 10);
    days.push({ time: `${name}T10:00:00Z`, n: totals.get(name) || 0 });
  }
  return Response.json(days);
}

export default {
  async fetch(request, env, context) {
    const url = new URL(request.url);
    if (url.pathname === '/hit' && request.method === 'POST') return count(request, env);
    if (url.pathname === '/appcast.xml') {
      if (request.method === 'GET') context.waitUntil(count(request, env));
      return new Response(null, { status: 302, headers: { Location: `${SITE}/appcast.xml`, 'Cache-Control': 'no-store' } });
    }
    if (env.STATS_PATH && url.pathname === env.STATS_PATH) return stats(url, env);
    return new Response('Not found', { status: 404 });
  },
};
