#!/usr/bin/env python3
"""Post WTFML updates to Discord as embeds. Standard library only, run by .github/workflows/discord.yml.

  discord_post.py digest FILE...   post English dev digests (.github/discord/YYYY-MM-DD.md)
  discord_post.py release          post the English half of the release in $GITHUB_EVENT_PATH
  discord_post.py selftest         check the parser and the Discord size limits
  add --dry-run to print the payload instead of posting

Digest format (written in English when pushing to dev; only newly added files are posted):

  # Dev update — Nov 29, 2026        title (optional; defaults to the file date)
  One short intro paragraph.          description (optional)
  ## New / ## Improvements / ## Fixes one embed field per section, "- " bullets
  #123 becomes a link to issue 123.

Release notes are bilingual and both halves stay visible on GitHub, so readers pick one:

  ## 中文                              Chinese notes, ### per category
  ## English                           English notes, ### per category (only this half is posted)

A release without an "## English" section is skipped.
"""
import json
import os
import re
import sys
import time
import urllib.error
import urllib.request

COLOR = 0x6C68BC
REPO = os.environ.get('GITHUB_REPOSITORY', 'wtfml/WTFML')
SHA = os.environ.get('GITHUB_SHA', 'dev')
ICON = f'https://raw.githubusercontent.com/{REPO}/{SHA}/assets/app/wtfml-256.png'
# Discord limits: title 256, description 4096, field name 256, value 1024, 25 fields, 6000 per message.
FIELD_MAX, DESC_MAX, MSG_MAX, FIELDS_MAX = 1024, 4096, 5800, 25
EN_HEADING = re.compile(r'(#{1,2})\s+English\s*$', re.I)


def linkify(text):
    return re.sub(r'(?<![\w/\[&])#(\d+)\b', rf'[#\1](https://github.com/{REPO}/issues/\1)', text)


def cut(text, n):
    return text if len(text) <= n else text[:n - 1].rstrip() + '…'


def parse(md):
    """Markdown -> (title, description, [(section, [lines])]). Empty sections are dropped."""
    title, intro, sections = '', [], []
    for raw in md.splitlines():
        line = raw.rstrip()
        m = re.match(r'(#{1,3})\s+(.*)', line)
        if m and len(m.group(1)) == 1 and not title and not sections:
            title = m.group(2).strip()
        elif m:
            sections.append((m.group(2).strip(), []))
        elif line.strip():
            bullet = re.match(r'(\s*)[-*]\s+(.*)', line)
            if bullet:
                line = ('  ◦ ' if bullet.group(1) else '• ') + bullet.group(2)
            (sections[-1][1] if sections else intro).append(linkify(line))
    return title, '\n'.join(intro), [(n, ls) for n, ls in sections if ls]


def to_fields(sections):
    """Split each section into ≤1024-char field values on line boundaries."""
    fields = []
    for name, lines in sections:
        chunk = ''
        for line in lines:
            line = cut(line, FIELD_MAX)
            if chunk and len(chunk) + 1 + len(line) > FIELD_MAX:
                fields.append({'name': cut(name, 256), 'value': chunk})
                name, chunk = '​', line
            else:
                chunk = f'{chunk}\n{line}' if chunk else line
        fields.append({'name': cut(name, 256), 'value': chunk})
    return fields


def embed_size(e):
    return sum(len(e.get(k, '')) for k in ('title', 'description')) + len(e.get('footer', {}).get('text', '')) + \
        sum(len(f['name']) + len(f['value']) for f in e.get('fields', []))


def build_messages(head, fields):
    """head = embed without fields. Returns payloads, splitting fields over extra messages if too big."""
    messages, embed = [], dict(head)
    embed['fields'] = []
    for f in fields:
        if len(embed['fields']) == FIELDS_MAX or embed_size(embed) + len(f['name']) + len(f['value']) > MSG_MAX:
            messages.append(embed)
            embed = {'color': COLOR, 'fields': []}
        embed['fields'].append(f)
    messages.append(embed)
    return [{'username': 'WTFML', 'avatar_url': ICON, 'embeds': [e], 'allowed_mentions': {'parse': []}}
            for e in messages]


def digest_messages(path, md):
    title, intro, sections = parse(md)
    date = re.match(r'(\d{4}-\d{2}-\d{2})', os.path.basename(path)).group(1)
    head = {
        'title': cut(title or f'Dev update — {date}', 256),
        'url': f'https://github.com/{REPO}/commits/dev',
        'color': COLOR,
        'description': cut(intro, DESC_MAX),
        'footer': {'text': 'On the dev branch · ships in the next release'},
        'timestamp': f'{date}T12:00:00Z',
    }
    return build_messages(head, to_fields(sections))


def english_section(body):
    """Text under the "## English" heading, up to the next heading of the same or higher level."""
    lines = body.splitlines()
    for i, line in enumerate(lines):
        m = EN_HEADING.match(line.strip())
        if m:
            out = []
            for rest in lines[i + 1:]:
                h = re.match(r'(#{1,6})\s', rest)
                if h and len(h.group(1)) <= len(m.group(1)):
                    break
                out.append(rest)
            return '\n'.join(out)
    return None


def release_messages(release):
    english = english_section(release.get('body') or '')
    if english is None:
        return []
    _, intro, sections = parse(english)
    fields = to_fields(sections)
    exe = [a for a in release.get('assets', []) if a['name'].lower().endswith('.exe')]
    sums = [a for a in release.get('assets', []) if a['name'].upper().startswith('SHA256')]
    links = [f"[{a['name']}]({a['browser_download_url']}) · {a['size'] / 1048576:.1f} MB" for a in exe]
    links += [f"[{a['name']}]({a['browser_download_url']})" for a in sums]
    fields.append({'name': 'Download', 'value': cut('\n'.join(links) or f"[Release page]({release['html_url']})",
                                                    FIELD_MAX)})
    head = {
        'title': cut(f"WTFML {release['tag_name']}" + (' (pre-release)' if release.get('prerelease') else ''), 256),
        'url': release['html_url'],
        'color': COLOR,
        'description': cut(intro, DESC_MAX),
        'footer': {'text': 'Release'},
    }
    if release.get('published_at'):
        head['timestamp'] = release['published_at']
    return build_messages(head, fields)


def post(payload):
    url = os.environ.get('DISCORD_WEBHOOK_URL', '')
    if not url:
        sys.exit('DISCORD_WEBHOOK_URL is not set')
    url += ('&' if '?' in url else '?') + 'wait=true'
    data = json.dumps(payload).encode()
    headers = {'Content-Type': 'application/json', 'User-Agent': f'WTFML-Discord (https://github.com/{REPO}, 1.0)'}
    for attempt in range(3):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, data, headers), timeout=30):
                return
        except urllib.error.HTTPError as e:
            body = e.read().decode(errors='replace')
            if e.code == 429 and attempt < 2:
                time.sleep(float(json.loads(body or '{}').get('retry_after', 2)) + 0.5)
                continue
            sys.exit(f'Discord returned {e.code}: {body[:500]}')


def send(messages, dry):
    for p in messages:
        if dry:
            print(json.dumps(p, ensure_ascii=False, indent=2))
        else:
            post(p)
            time.sleep(1)


def selftest():
    md = ('# Dev update — Nov 29, 2026\nIntro (#12).\n\n## New\n- Alpha (#194)\n  - nested\n\n## Empty\n\n'
          '## Fixes\n' + ''.join(f'- fix number {i} with some padding text to fill space\n' for i in range(200)))
    title, intro, sections = parse(md)
    assert title == 'Dev update — Nov 29, 2026', title
    assert intro == f'Intro ([#12](https://github.com/{REPO}/issues/12)).', intro
    assert [s[0] for s in sections] == ['New', 'Fixes'], sections
    assert sections[0][1][1] == '  ◦ nested'
    assert linkify('a/#3 [#4](x) &#5; #6') == f'a/#3 [#4](x) &#5; [#6](https://github.com/{REPO}/issues/6)'
    msgs = digest_messages('.github/discord/2026-11-29.md', md)
    assert len(msgs) > 1, 'long digest should split into several messages'
    for p in msgs:
        e = p['embeds'][0]
        assert embed_size(e) <= 6000 and len(e['fields']) <= FIELDS_MAX
        assert all(len(f['value']) <= FIELD_MAX and f['value'] for f in e['fields'])
    assert release_messages({'body': '只有中文', 'tag_name': 'v1', 'html_url': 'u'}) == []
    rel = {'body': '## 中文\n### 启动\n- 更快\n\n## English\n### Launch\n- Faster\n', 'tag_name': 'v0.6.3',
           'html_url': 'https://x', 'assets': [{'name': 'W.exe', 'size': 2 * 1048576, 'browser_download_url': 'd'}]}
    e = release_messages(rel)[0]['embeds'][0]
    assert [f['name'] for f in e['fields']] == ['Launch', 'Download'], e['fields']
    assert e['fields'][1]['value'] == '[W.exe](d) · 2.0 MB'
    assert '更快' not in json.dumps(e, ensure_ascii=False)
    rel['body'] = '## English\n### Launch\n- Faster\n\n## 中文\n### 启动\n- 更快\n'  # English first works too
    assert '更快' not in json.dumps(release_messages(rel), ensure_ascii=False)
    print('selftest ok')


def main(argv):
    sys.stdout.reconfigure(encoding='utf-8')  # Windows consoles default to GBK
    dry = '--dry-run' in argv
    args = [a for a in argv if a != '--dry-run']
    if not args or args[0] == 'selftest':
        return selftest()
    if args[0] == 'digest':
        files = [f for f in args[1:] if re.match(r'\d{4}-\d{2}-\d{2}.*\.md$', os.path.basename(f))]
        if not files:
            print('No new digest files.')
        for f in sorted(files):
            with open(f, encoding='utf-8') as fh:
                send(digest_messages(f, fh.read()), dry)
            if not dry:
                print(f'Posted {f}')
    elif args[0] == 'release':
        with open(os.environ['GITHUB_EVENT_PATH'], encoding='utf-8') as fh:
            msgs = release_messages(json.load(fh)['release'])
        if not msgs:
            print('::notice::Release body has no "## English" section; nothing posted.')
        send(msgs, dry)
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main(sys.argv[1:])
