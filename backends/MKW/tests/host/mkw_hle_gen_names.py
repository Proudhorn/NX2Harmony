import os, sys   # the table: argv[1], else the project's docs/review/imports-v917504.tsv
rows = [l.rstrip('\n').split('\t') for l in open(sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    os.path.dirname(os.path.abspath(__file__)), '..', '..', 'docs', 'review', 'imports-v917504.tsv'), encoding='utf-8')][1:]
sdk_left = ['_ZN2nn2ro12LookupSymbolEPmPKc', '_ZN2nn2ro18LookupModuleSymbolEPmPKNS0_6ModuleEPKc']   # DESIGN-MKW.md 4.6: left to the sdk
port = sorted({r[1] for r in rows if r[2] == '从 nxnative 移植'} - set(sdk_left))
stub = sorted({r[1] for r in rows if r[2] == '打桩' and r[4] != '—'})
weak = sorted({r[1] for r in rows if r[2] == '打桩' and r[4] == '—'})
oot = sorted({r[1] for r in rows if r[2] == 'OoT 已有'})
fs41 = ['_ZN2nn2fs16GetPathLengthMaxEPmPKc','_ZN2nn2fs21GetEntryNameLengthMaxEPmPKc','_ZN2nn2fs21GetUtf16PathLengthMaxEPbPmPKc','_ZN2nn2fs26GetUtf16EntryNameLengthMaxEPbPmPKc',
        '_ZN2nn2fs6detail18IsEnabledAccessLogEj','_ZN2nn2fs6detail18IsEnabledAccessLogEv','_ZN2nn2fs15RenameDirectoryEPKcS2_','_ZN2nn2fs15DeleteDirectoryEPKc','_ZN2nn2fs13IsPathMountedEPKc']
with open('test/mkw_names.h', 'w', newline='\n') as f:
    f.write('/* generated from docs/review/imports-v917504.tsv (ported, stubbed with code, section 4.1) and the OoT-answered / weak names */\n')
    for tag, lst in (('MKW_ANSWERED', port + stub + fs41), ('MKW_NOT_ANSWERED', oot + weak + sdk_left)):
        f.write(f'static const char *const {tag}[] = {{\n' + ''.join(f'    "{n}",\n' for n in lst) + '};\n')
print(len(port), len(stub), len(fs41), len(oot), len(weak), len(sdk_left))
