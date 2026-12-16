"""Check the launch overlay using the actual SD cache path matcher."""
from pathlib import Path
import tempfile, subprocess, sys
src = Path(__file__).resolve().parents[1] / 'source'
sd = (src / 'sd_cache.c').read_text()
match = (src / 'sd_read_cache.h').read_text()
start = match.index('static inline int sd_cache_same_path(')
code = '#include "ue_compute.h"\n#include <assert.h>\n' + match[start:match.index('\n}',start)+2]
code += '\n' + sd[sd.index('static char ue_original'):sd.index('#endif',sd.index('static char ue_original'))]
code += r'''
int main(int argc, char **argv)
{
    char path[1024];
    assert(argc == 3);
    int ok = ue_compute_copy(argv[1],"sdmc:/Local","sdmc:/copy.ini",path,sizeof(path));
    assert(ok == atoi(argv[2]));
    if (!ok) return 0;
    wine_nx_ue_publish(path,"sdmc:/copy.ini");
    assert(!strcmp(ue_read_path(path,0),"sdmc:/copy.ini"));
    assert(!strcmp(ue_read_path(path+5,0),"/copy.ini"));
    assert(!strcmp(ue_read_path("/other/engine.ini",1),"/other/engine.ini"));
    assert(ue_read_path(path,1)==path && ue_read_path(path,0)==path);
    return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    exe = Path(d)/'check'
    subprocess.run(['cc','-I',src,'-fsanitize=address,undefined','-x','c','-','-o',exe],input=code,text=True,check=True)
    name = sys.argv[2] if len(sys.argv)>2 and sys.argv[1]!='--polaris' else 'Demo'
    target = f'/games/Example/{name}/Binaries/Win64/{name}-Win64-Shipping.exe'
    src_ini = Path(d)/'sdmc:/Local/Example/Saved/Config/Windows/Engine.ini'
    src_ini.parent.mkdir(parents=True)
    data = Path(sys.argv[1]).read_bytes() if len(sys.argv)>1 and sys.argv[1]!='--polaris' else b'[Core.System]\r\nPaths=../../../Demo/Plugins/Foo\r\n'
    for ini, arg, ok in [(data,target,1),(data+b'\n[systemsettings]\n',target,0),
            (data+b'\nr.PSOPrecache.GlobalComputeShaders=1',target,0),
            (data+b'\nr.PSOPrecaching=1',target,0), (data+b'\nr.ShaderPipelineCache.Enabled=1',target,0),
            (b'[Core.System]\n',target,0),(data,'/games/Example/Game.exe',0),(data+b'\0',target,0)]:
        src_ini.write_bytes(ini)
        subprocess.run([exe,arg,str(ok)],cwd=d,check=True)
        assert src_ini.read_bytes()==ini
        if ok:
            result = (Path(d)/'sdmc:/copy.ini').read_bytes()
            assert result.startswith(data) and b'DoNotPrecompileComputePSO=1' in result
            shared_defaults = result[len(data):]

    # Previously published compute settings may have been saved by Unreal.
    # No extra section, duplicated options, or changes to a custom profile.
    folder = 'TEKKEN 8'
    exe_path = f'/games/{folder}/Polaris/Binaries/Win64/Polaris-Win64-Shipping.exe'
    src_ini = Path(d)/f'sdmc:/Local/{folder}/Saved/Config/Windows/Engine.ini'
    src_ini.parent.mkdir(parents=True)
    base = b'[Core.System]\r\nPaths=../../../Polaris/Plugins/Foo\r\n'
    old = base+b'\r\n[SystemSettings]\r\nr.ShaderPipelineCache.DoNotPrecompileComputePSO=1\r\nr.PSOPrecache.GlobalComputeShaders=0\r\n\r\n'
    if '--polaris' in sys.argv:
        old = Path(sys.argv[sys.argv.index('--polaris')+1]).read_bytes()
    for data, expected in [(base,1),(old,0),(old+b'r.PSOPrecaching=1\r\n',0),
                           (base+b'[SystemSettings]\r\nUserSetting=1\r\n',0),
                           (base+b'r.ShaderPipelineCache.Enabled=1\r\n',0),
                           (base+b'[SystemSettings]\r\n'+old,0)]:
        src_ini.write_bytes(data)
        subprocess.run([exe,exe_path,str(expected)],cwd=d,check=True)
        assert src_ini.read_bytes()==data
        if expected:
            output=(Path(d)/'sdmc:/copy.ini').read_bytes()
            assert output.startswith(data) and output.count(b'[SystemSettings]')==1
            assert b'r.PSOPrecaching=' not in output and b'r.ShaderPipelineCache.Enabled=' not in output
            assert output[len(data):] == shared_defaults
