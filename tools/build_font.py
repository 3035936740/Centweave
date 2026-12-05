# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
# Output font retains OFL-1.1 and original copyright metadata.
import sys
sys.path.insert(0,'downloads/python')
import fontTools
if fontTools.__version__ != '4.53.1': raise RuntimeError('Use fontTools==4.53.1 for deterministic generation')
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont
from pathlib import Path

if sys.argv[1:] == ['--japanese']:
    src = Path('build/noto-jp-language-pack/NotoSansJP-VF.ttf')
    font = TTFont(src, recalcTimestamp=False)
    instantiateVariableFont(font, {'wght': 400}, inplace=True, updateFontNames=True)
    names = {1: 'Centweave Sans JP', 2: 'Regular', 4: 'Centweave Sans JP Regular',
             6: 'CentweaveSansJP-Regular', 16: 'Centweave Sans JP', 17: 'Regular'}
    for record in font['name'].names:
        if record.nameID in names:
            record.string = names[record.nameID].encode(record.getEncoding())
    font.save('resources/fonts/CentweaveSansJP-Regular.ttf')
    sys.exit(0)

font=TTFont('downloads/fonts/NotoSansSC-variable.ttf',recalcTimestamp=False);print('axes',[(a.axisTag,a.defaultValue) for a in font['fvar'].axes],flush=True)
font=instantiateVariableFont(font,{'wght':400},inplace=True)
for record in font['name'].names:
 if record.nameID in (1,2,4,6,16,17):
  value={1:'Centweave Sans SC',2:'Regular',4:'Centweave Sans SC Regular',6:'CentweaveSansSC-Regular',16:'Centweave Sans SC',17:'Regular'}[record.nameID]
  record.string=value.encode(record.getEncoding())
font.save('resources/fonts/CentweaveSansSC-Regular.ttf');print('static font bytes',Path('resources/fonts/CentweaveSansSC-Regular.ttf').stat().st_size,flush=True)
