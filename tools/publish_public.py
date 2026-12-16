#!/usr/bin/env python3
"""Publish a snapshot of this (private) repository to the public one, without its history.

The public repository gets one new commit per release with the tracked files of HEAD, except the Markdown files
that are not in PUBLIC_DOCS. Links from the published docs to the private ones become plain text.

Usage: python3 tools/publish_public.py "Commit message" [--push]
The public clone lives in ../pes-vita-ps2-public (created on first use).
"""
import os, re, shutil, subprocess, sys, tempfile

PUBLIC_URL = 'https://github.com/ismaelmelgar/pes-vita-ps2.git'
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLONE = os.path.join(os.path.dirname(ROOT), 'pes-vita-ps2-public')
PUBLIC_DOCS = {
    'README.md', 'README.es.md',
    'docs/INSTALL.md', 'docs/es/INSTALAR.md',
    'docs/CONTROLS.md', 'docs/es/CONTROLES.md',
    'docs/IMPORT_SAVES.md', 'docs/es/IMPORTAR_PARTIDAS.md',
    'docs/MEMORY_CARD.md', 'docs/es/TARJETA.md',
    'docs/RELEASE_NOTES.md', 'docs/es/NOTAS_VERSION.md',
    'docs/PES5.md', 'docs/es/PES5.md',
    'games/pes5/docs/INSTALL_VITA.md', 'games/pes5/docs/es/INSTALAR_VITA.md',
    'docs/REFERENCES.md', 'docs/es/REFERENCIAS.md',  # credits to other projects stay public
}
# Sentences that only point to private docs: reworded in the public copy (the script stops if one no longer matches).
EDITS = {
    'README.md': [
        ('Developer notes:\n  [boot and builds](games/pes5/docs/BOOT.md), [shared-core changes](games/pes5/docs/CORE_CHANGES.md),\n'
         '  [how PES5 reuses PES6](docs/PES5.md).', 'How PES5 reuses PES6: [docs/PES5.md](docs/PES5.md).'),
        ('Developer documentation: [project status](docs/STATUS.md), [graphics](docs/GRAPHICS.md),\n'
         '[two cores](docs/TWO_CORES.md), [optimization](docs/OPTIMIZATION.md), [log format](docs/LOG_FORMAT.md),\n'
         '[memory card](docs/MEMORY_CARD.md), [references](docs/REFERENCES.md).',
         'More: [memory card](docs/MEMORY_CARD.md), [references](docs/REFERENCES.md).'),
    ],
    'README.es.md': [
        ('Notas de desarrollo:\n  [arranque y compilación](games/pes5/docs/es/ARRANQUE.md), [cambios en el núcleo](games/pes5/docs/es/CAMBIOS_NUCLEO.md),\n'
         '  [cómo PES5 reutiliza PES6](docs/es/PES5.md).', 'Cómo PES5 reutiliza PES6: [docs/es/PES5.md](docs/es/PES5.md).'),
        ('Documentación técnica: [estado del proyecto](docs/STATUS.md) (en inglés), [gráficos](docs/es/GRAFICOS.md),\n'
         '[dos núcleos](docs/es/DOS_NUCLEOS.md), [optimización](docs/es/OPTIMIZACION.md),\n'
         '[formato de los registros](docs/es/FORMATO_REGISTROS.md), [tarjeta de memoria](docs/es/TARJETA.md) y\n'
         '[referencias](docs/es/REFERENCIAS.md).',
         'Más: [tarjeta de memoria](docs/es/TARJETA.md) y [referencias](docs/es/REFERENCIAS.md).'),
    ],
    'docs/INSTALL.md': [(' The log format is described in [Log format](LOG_FORMAT.md).', '')],
    'docs/es/INSTALAR.md': [(' El formato está en [Formato de los registros](FORMATO_REGISTROS.md).', '')],
    'docs/RELEASE_NOTES.md': [('Details and measurements: [Project status](STATUS.md).\n', '')],
    'docs/es/NOTAS_VERSION.md': [('Detalles y mediciones: [Estado del proyecto](../STATUS.md) (en inglés).\n', '')],
}
LINK = re.compile(r'\[([^\]]+)\]\(([^)#\s]+\.md)(#[^)]*)?\)')


def run(*cmd, cwd=None, out=False):
    r = subprocess.run(cmd, cwd=cwd, check=True, text=True, capture_output=out)
    return r.stdout if out else None


def unlink_private(path, text):
    for old, new in EDITS.get(path, []):
        if old not in text:
            sys.exit(f'{path}: text to reword not found, update EDITS: {old[:60]!r}')
        text = text.replace(old, new)
    base = os.path.dirname(path)
    def fix(m):
        target = os.path.normpath(os.path.join(base, m.group(2)))
        return m.group(0) if target in PUBLIC_DOCS else m.group(1)
    return LINK.sub(fix, text)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    message, push = sys.argv[1], '--push' in sys.argv
    if run('git', 'status', '--porcelain', '--untracked-files=no', cwd=ROOT, out=True).strip():
        sys.exit('Commit your changes first: the snapshot is taken from HEAD.')
    if not os.path.isdir(CLONE):
        run('git', 'clone', PUBLIC_URL, CLONE)
    with tempfile.TemporaryDirectory() as tmp:
        run('sh', '-c', f'git archive HEAD | tar -x -C "{tmp}"', cwd=ROOT)
        for d, _, files in os.walk(tmp):
            for f in files:
                p = os.path.join(d, f); rel = os.path.relpath(p, tmp)
                if rel.endswith('.md'):
                    if rel not in PUBLIC_DOCS:
                        os.remove(p)
                    else:
                        with open(p) as fh: s = fh.read()
                        with open(p, 'w') as fh: fh.write(unlink_private(rel, s))
        missing = PUBLIC_DOCS - {os.path.relpath(os.path.join(d, f), tmp) for d, _, fs in os.walk(tmp) for f in fs}
        if missing:
            sys.exit(f'Public docs missing from HEAD: {sorted(missing)}')
        # Replace the clone's contents (keeping its .git) with the snapshot.
        for e in os.listdir(CLONE):
            if e != '.git':
                p = os.path.join(CLONE, e)
                shutil.rmtree(p) if os.path.isdir(p) and not os.path.islink(p) else os.remove(p)
        shutil.copytree(tmp, CLONE, dirs_exist_ok=True, symlinks=True)
    run('git', 'add', '-A', cwd=CLONE)
    if not run('git', 'status', '--porcelain', cwd=CLONE, out=True).strip():
        print('Nothing changed since the last publication.'); return
    run('git', 'commit', '-q', '-m', message, cwd=CLONE)
    print(run('git', 'show', '--stat', '--oneline', 'HEAD', cwd=CLONE, out=True)[-600:])
    if push:
        run('git', 'push', '-q', 'origin', 'HEAD', cwd=CLONE)
        print('Pushed to', PUBLIC_URL)
    else:
        print(f'Review it in {CLONE}, then run again with --push (or push from there).')


if __name__ == '__main__':
    main()
