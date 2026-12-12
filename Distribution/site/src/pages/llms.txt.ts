// llms.txt: the page in plain Markdown, for AI assistants and the crawlers
// that read it (https://llmstxt.org).
import type { APIRoute } from 'astro';
import { release, site, repo, installCommand, brewCommand } from '../release';
import { name, description, worksWith, steps, features, faq } from '../content';

export const GET: APIRoute = () => {
  const text = `# ${name}

> ${description}

- Price: free, no account
- License: GNU GPLv3 (open source)
- Source: ${repo}
- Platform: macOS ${release.minMacOS} or later, Apple silicon and Intel
- Current version: ${release.version}
- Download: ${release.dmgUrl}
- Website: ${site}/

## How it works

${steps.map((s, i) => `${i + 1}. **${s.title}.** ${s.text}`).join('\n')}

Works with ${worksWith.slice(0, -1).join(', ')} and ${worksWith[worksWith.length - 1]}.

## Features

- **Two mixes.** Every input has a level into the call (Brooky Out) and a level into your headphones.
- **Apps and the whole Mac as inputs** (macOS 14.2 or later). With the whole Mac, call apps and Brooky are left out.
- **A mixer in the menu bar** with every input's call and headphone level and mute.
${features.map((f) => `- **${f.title}.** ${f.text}`).join('\n')}

## Install

- Download the dmg and drag Brooky into Applications: ${release.dmgUrl}
- Terminal: \`${installCommand}\`
- Homebrew: \`${brewCommand}\`

## Questions

${faq.map(({ q, a }) => `### ${q}\n\n${a}`).join('\n\n')}
`;
  return new Response(text, { headers: { 'Content-Type': 'text/plain; charset=utf-8' } });
};
