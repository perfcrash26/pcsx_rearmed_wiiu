# The Wii U tile icon from upstream's own PCSX icon (frontend/pandora/pcsx.png, 60x60 RGBA): doubled with
# nearest-neighbour to 120x120 (stays sharp) and centred on a 128x128 white tile.
#   python3 make_icon.py ../pandora/pcsx.png icon.png   (needs Pillow)
import sys
from PIL import Image
src = Image.open(sys.argv[1]).convert('RGBA')
assert src.size == (60, 60), src.size
big = src.resize((120, 120), Image.NEAREST)
tile = Image.new('RGBA', (128, 128), (255, 255, 255, 255))
tile.alpha_composite(big, (4, 4))
tile.convert('RGB').save(sys.argv[2], optimize=True)
