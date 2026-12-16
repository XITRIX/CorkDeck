"""Check the Switch 2 virtual EDID timing and checksum against the desktop."""
from pathlib import Path
import re
src=(Path(__file__).resolve().parents[2]/"dlls/win32u/winnx_drv.c").read_text()
raw=src.split('nx_output_edid[128] =',1)[1].split('};',1)[0]
edid=bytes(int(x,16) for x in re.findall(r'0x[0-9a-f]{2}',raw))
assert len(edid)==128 and not sum(edid)%256 and not edid[126]
assert edid[:8]==bytes.fromhex('00 ff ff ff ff ff ff 00')
assert edid[18:20]==bytes([1,4]) and edid[20]&128 and edid[24]&2
d=edid[54:72]
w,h=d[2]+((d[4]&240)<<4), d[5]+((d[7]&240)<<4)
bw,bh=d[3]+((d[4]&15)<<8), d[6]+((d[7]&15)<<8)
clock=int.from_bytes(d[:2],'little')*10000
assert (w,h)==tuple(int(re.search(r'#define WINE_NX_SCREEN_'+x+r' (\d+)',src)[1]) for x in 'WH')
assert clock==60*(w+bw)*(h+bh)
assert edid[75]==252 and edid[77:90].strip()==b'CorkDeck LCD'
print(f'Virtual monitor EDID checksum, identity and {w}x{h} at 60 Hz passed')
