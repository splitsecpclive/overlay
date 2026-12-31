// Renders the repository's README.md into dist/index.html, so the page at
// overlay.splitsecpc.live says what the README says.
import { cpSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { Marked } from 'marked';

const repo = 'https://github.com/splitsecpclive/overlay';
const here = (path) => new URL(path, import.meta.url);

// GitHub's heading anchors, so links within the README keep working.
const seen = new Map();
function slug(text) {
  const base = text.toLowerCase().replace(/[^\p{L}\p{N}\s_-]/gu, '').replace(/\s/g, '-');
  const n = seen.get(base) ?? 0;
  seen.set(base, n + 1);
  return n ? `${base}-${n}` : base;
}

const marked = new Marked({
  gfm: true,
  // Relative links point into the repository; the images in docs/ are copied.
  walkTokens(token) {
    if (token.type === 'link' && !/^([a-z]+:|#)/i.test(token.href)) token.href = `${repo}/blob/main/${token.href}`;
  },
  renderer: {
    heading({ tokens, depth, text }) {
      return `<h${depth} id="${slug(text)}">${this.parser.parseInline(tokens)}</h${depth}>\n`;
    },
  },
});

const body = marked
  .parse(readFileSync(here('../README.md'), 'utf8'))
  .replaceAll('<table>', '<div class="scroll"><table>')
  .replaceAll('</table>', '</table></div>');

rmSync(here('dist'), { recursive: true, force: true });
mkdirSync(here('dist'));
cpSync(here('public'), here('dist'), { recursive: true });
cpSync(here('../docs'), here('dist/docs'), { recursive: true, filter: (path) => !path.endsWith('.md') });
writeFileSync(here('dist/index.html'), readFileSync(here('template.html'), 'utf8').replace('<!--readme-->', () => body));
