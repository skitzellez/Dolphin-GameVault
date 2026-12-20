# Dolphin for Game Vault: makes Data/Sys/GameVault/lang/<code>.txt, the Xbox menu's words in Game Vault's languages
# (pt = Portuguese (Brazil), es, fr, de, it), read by Source/Core/UICommon/ImGuiMenu/GvLang.h.
# Every GvT("...") line of the menu sources is looked up in Dolphin's own translations (Languages/po), then in
# Tools/GameVault/menu_lang_extra.tsv (Game Vault's own: English<TAB>pt<TAB>es<TAB>fr<TAB>de<TAB>it), which wins.
#   python Tools/GameVault/make_menu_lang.py [--missing]     --missing lists the lines nobody translated yet
import io, os, re, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
SOURCES = ['Source/Core/VideoCommon/OnScreenDisplay.cpp',
           'Source/Core/VideoCommon/HiresTextures.cpp',
           'Source/Core/VideoCommon/GvEnhance/Feature.cpp',
           'Source/Core/UICommon/ImGuiMenu/GvEnhanceMenu.cpp',
           'Source/Core/UICommon/ImGuiMenu/ImGuiFrontend_Settings.cpp',
           'Source/Core/UICommon/ImGuiMenu/ImGuiMappingWindow.cpp']
LANGS = [('pt', 'pt_BR'), ('es', 'es'), ('fr', 'fr'), ('de', 'de'), ('it', 'it')]
LIT = r'"((?:[^"\\\n]|\\.)*)"'


def unescape_c(s):
    return re.sub(r'\\(.)', lambda m: {'n': '\n', 't': '\t', '"': '"', '\\': '\\'}.get(m.group(1), m.group(1)), s)


def po_table(name):
    text = io.open(os.path.join(ROOT, 'Languages', 'po', name + '.po'), encoding='utf-8').read()
    table = {}
    for block in text.split('\n\n'):
        if '#, fuzzy' in block:
            continue
        m = re.search(r'^msgid ((?:"(?:[^"\\]|\\.)*"\s*)+)^msgstr ((?:"(?:[^"\\]|\\.)*"\s*)+)', block, re.M)
        if not m:
            continue
        en = unescape_c(''.join(re.findall(LIT, m.group(1))))
        tr = unescape_c(''.join(re.findall(LIT, m.group(2))))
        if en and tr:
            # Qt accelerators (&File) mean nothing on the Xbox menu
            table.setdefault(en.replace('&&', '\0').replace('&', '').replace('\0', '&'),
                             tr.replace('&&', '\0').replace('&', '').replace('\0', '&'))
    return table


def menu_lines():
    lines = []
    for src in SOURCES:
        text = io.open(os.path.join(ROOT, src), encoding='utf-8').read()
        for m in re.finditer(r'GvT\(((?:\s*"(?:[^"\\\n]|\\.)*")+)\s*\)', text):
            s = unescape_c(''.join(re.findall(LIT, m.group(1)))).split('##')[0]
            if s and s not in lines:
                lines.append(s)
    return lines


def extra():
    path = os.path.join(ROOT, 'Tools', 'GameVault', 'menu_lang_extra.tsv')
    table = {}
    if os.path.exists(path):
        for line in io.open(path, encoding='utf-8'):
            line = line.rstrip('\r\n')
            if not line or line.startswith('#'):
                continue
            cols = line.split('\t')
            if len(cols) == 6:
                en = cols[0].replace('\\n', '\n')
                table[en] = [c.replace('\\n', '\n') for c in cols[1:]]
    return table


def main():
    lines, ex = menu_lines(), extra()
    out_dir = os.path.join(ROOT, 'Data', 'Sys', 'GameVault', 'lang')
    os.makedirs(out_dir, exist_ok=True)
    missing = set()
    for i, (code, po) in enumerate(LANGS):
        table = po_table(po)
        rows, n = [], 0
        for en in lines:
            tr = ex[en][i] if en in ex else table.get(en)
            if not tr and en.endswith(':'):
                t2 = table.get(en[:-1])
                tr = t2 + ':' if t2 else None
            if not tr:
                missing.add(en)
                continue
            # a format line must keep its % fields in the same order, or the menu would print garbage
            if re.findall(r'%[-+ #0-9.]*l*[sdufxXc%]', en) != re.findall(r'%[-+ #0-9.]*l*[sdufxXc%]', tr):
                missing.add(en)
                continue
            n += 1
            rows.append(en.replace('\n', '\\n') + '\t' + tr.replace('\n', '\\n'))
        with io.open(os.path.join(out_dir, code + '.txt'), 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(rows) + '\n')
        print(f'{code}: {n} of {len(lines)} menu lines')
    if '--missing' in sys.argv:
        for en in lines:
            if en in missing and en not in ex:
                print('MISSING\t' + en.replace('\n', '\\n'))


main()
