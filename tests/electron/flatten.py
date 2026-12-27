# platform: host-agnostic -- Python 2.7 and 3, since 10.9 has only the first.
#   usage: flatten.py REPORT...
#          Writes REPORT.txt beside each drydock-electron report: a line for each thing it says, for tests to look for.
#          Exits 1 for a report whose lists aren't in the order of their paths.
import io, json, sys

def name(v):
    return 'null' if v is None else u'%s' % v

for path in sys.argv[1:]:
    raw = open(path, 'rb').read()
    r = json.loads(raw.decode('utf-8'))
    out = [u'fields ' + u' '.join(sorted(r))]
    for part, key in ('removed', 'path'), ('archives', 'path'), ('findings', 'place'), ('notes', 'place'):
        order = [x[key].encode('utf-8') for x in r[part]]
        if order != sorted(order): sys.exit('%s: its %s are not in order' % (path, part))
    for f in r['findings']:
        out.append(u'finding %s %s %s: %s' % (f['code'], f['outcome'], f['place'] or 'app', f['why']))
        out.append(u'more %s id=%s if_used=%s' % (f['code'], name(f['id']), name(f['if_used'])))
    for f in r['notes']:
        out.append(u'note %s %s: %s' % (f['code'], f['place'] or 'app', f['why']))
    for part in ('bundle', 'electron', 'payload', 'unread', 'content'):
        for k in sorted(r[part]):
            if k != 'evidence': out.append(u'%s.%s=%s' % (part, k, name(r[part][k])))
    out += [u'evidence %s: %s' % (e['path'], e['text']) for e in r['electron']['evidence']]
    out += [u'fuses=null'] if r['fuses'] is None else [u'fuse ' + f for f in r['fuses']]
    out += [u'slice %s %s' % (s['path'], s['arch']) for s in r['slices']]
    out += [u'archive ' + a['path'] for a in r['archives']]
    out += [u'removed %s: %s' % (x['path'], x['reason']) for x in r['removed']]
    with io.open(path + '.txt', 'w', encoding='utf-8') as f:
        f.write(u'\n'.join(out) + u'\n')
