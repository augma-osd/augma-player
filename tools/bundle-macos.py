import os
import hashlib
import plistlib
import re
import shutil
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parent.parent
dtv_root = Path(os.environ.get('DTV_ROOT', str(root / '../../dtv'))).resolve()
app = root / 'dist/Augma Player.app/Contents'
mac, libs = app / 'MacOS', app / 'Frameworks'
mac.mkdir(parents=True, exist_ok=True)
if libs.exists():
    shutil.rmtree(libs)
libs.mkdir(parents=True, exist_ok=True)
(app / 'Resources').mkdir(parents=True, exist_ok=True)
subprocess.check_call(['ibtool', '--compile', str(app / 'Resources/MainMenu.nib'), str(root / 'ui/MainMenu.xib')])
sources = [('Augma Player', root / 'build/augma-player-launcher'),
           ('augma-player', root / 'build/augma-player'),
           ('tlvdemux', dtv_root / 'tlvdemux/build/tlvdemux')]
for name, source in sources:
    shutil.copy2(source, mac / name)
plist = {'CFBundleName': 'Augma Player', 'CFBundleDisplayName': 'Augma Player',
         'CFBundleIdentifier': 'moe.huggy.augma-player', 'CFBundleVersion': '1',
         'CFBundleShortVersionString': '0.1.0', 'CFBundlePackageType': 'APPL',
         'CFBundleExecutable': 'Augma Player', 'NSHighResolutionCapable': True,
         'CFBundleDocumentTypes': [
             {'CFBundleTypeName': name, 'CFBundleTypeRole': 'Viewer',
              'LSHandlerRank': rank, 'LSItemContentTypes': [uti],
              'CFBundleTypeExtensions': extensions}
             for name, rank, uti, extensions in [
                 ('ARIB MMT/TLV recording', 'Default', 'io.mpv.arib-mmt-tlv', ['mmts', 'tlv', 'mmt']),
                 ('AVCHD transport stream', 'Default', 'public.avchd-mpeg-2-transport-stream', ['m2ts', 'mts']),
                 ('MPEG transport stream', 'Alternate', 'public.mpeg-2-transport-stream', ['ts'])]],
         'UTImportedTypeDeclarations': [
             {'UTTypeIdentifier': 'io.mpv.arib-mmt-tlv', 'UTTypeConformsTo': ['public.movie'],
              'UTTypeDescription': 'ARIB MMT/TLV recording',
              'UTTypeTagSpecification': {'public.filename-extension': ['mmts','tlv','mmt']}}]}
with (app / 'Info.plist').open('wb') as f:
    plistlib.dump(plist, f)

seen = {}
def output(*cmd):
    return subprocess.check_output(cmd, text=True)
def process(path, original):
    info = output('otool', '-l', str(original))
    rpaths = re.findall(r'cmd LC_RPATH\s+cmdsize \d+\s+path (.+?) \(offset \d+\)', info)
    refs = [line.strip().split(' (compatibility version')[0]
            for line in output('otool', '-L', str(original)).splitlines()[1:]]
    for ref in refs:
        if ref.startswith(('/usr/lib/', '/System/Library/')):
            continue
        if ref.startswith('@rpath/'):
            name = ref[len('@rpath/'):]
            candidates = [Path(p.replace('@loader_path', str(original.parent)).replace('@executable_path', str(original.parent))) / name for p in rpaths]
            candidates += [dtv_root / 'libaribtlv/build-split' / name, dtv_root / 'tlvdemux/build' / name]
            source = next(p for p in candidates if p.exists())
        elif ref.startswith('@loader_path/'):
            source = original.parent / ref[len('@loader_path/'):]
        else:
            source = Path(ref)
        source = source.resolve()
        if source == original.resolve():
            continue
        name = hashlib.sha256(str(source).encode()).hexdigest()[:12] + '-' + source.name
        if source not in seen:
            dest = libs / name
            seen[source] = name
            shutil.copy2(source, dest)
            os.chmod(dest, 0o755)
            subprocess.check_call(['install_name_tool', '-id', '@rpath/' + name, str(dest)])
            process(dest, source)
        subprocess.check_call(['install_name_tool', '-change', ref, '@rpath/' + name, str(path)])
    subprocess.check_call(['install_name_tool', '-add_rpath', '@executable_path/../Frameworks', str(path)])

for name, original in sources:
    process(mac / name, original)
for path in libs.iterdir():
    subprocess.check_call(['codesign', '--force', '--sign', '-', str(path)])
for path in mac.iterdir():
    subprocess.check_call(['codesign', '--force', '--sign', '-', str(path)])
subprocess.check_call(['codesign', '--force', '--sign', '-', str(app.parent)])
