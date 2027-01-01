"""Wire the local NativeLayer into a private copy of apitrace 15.0.1's
offline D3D replay generator. No original application files are accessed."""
import re
import sys
from pathlib import Path

root = Path(sys.argv[1]).resolve()
native = Path(__file__).resolve().parents[1]
generated = native.parents[2] / 'work' / 'native'
if not (generated / 'NativeCommands.h').is_file():
    raise SystemExit('Generate the native headers with external/Build.ps1 -Native first.')

def update(name, patch):
    path = root / name
    old = path.read_text(encoding='utf-8-sig')
    new = patch(old)
    if new != old:
        path.write_text(new, encoding='utf-8', newline='\n')

def standalone(text):
    # This build only needs the offline player.
    return (text.replace('set (HAVE_DETOURS TRUE)', 'set (HAVE_DETOURS FALSE)')
                .replace('add_subdirectory (wrappers)', '')
                .replace('add_subdirectory (frametrim)', ''))

def deps(text):
    for unused in ('gtest/LICENSE', 'libbacktrace/LICENSE', 'detours/LICENSE.md'):
        text = text.replace(unused, '')
    return text

def player(text):
    if '# NativeLayer replay' in text:
        return text
    return text + f'''
# NativeLayer replay
target_sources(d3dretrace PRIVATE "{native.as_posix()}/NativeHooks.cpp" "{native.as_posix()}/replay/Replay.cpp")
target_include_directories(d3dretrace PRIVATE "{native.as_posix()}" "{generated.as_posix()}")
target_link_libraries(d3dretrace PRIVATE d3dcompiler dxguid windowsapp)
set_source_files_properties("{native.as_posix()}/NativeHooks.cpp" "{native.as_posix()}/replay/Replay.cpp"
    PROPERTIES COMPILE_OPTIONS "/std:c++20;/EHsc;/DNOMINMAX;/utf-8")
'''

def connect(text):
    if 'OfflinePresent(' in text:
        return text
    header = (generated / 'NativeCommands.h').read_text(encoding='ascii')
    commands = re.findall(r'FrameBridge_(\w+)\((ID3D11DeviceContext|ID3D11Device|IDXGISwapChain)\* self',header)
    assert ('Draw','ID3D11DeviceContext') in commands and ('ResizeBuffers','IDXGISwapChain') in commands
    method = '    def doInvokeInterfaceMethod(self, interface, method):\n'
    anchor = '    print(r\'#include "d3dstate.hpp"\')'
    if text.count(method)!=1 or text.count(anchor)!=1:
        raise SystemExit('Unexpected offline replay generator. Expected apitrace 15.0.1.')
    text = text.replace(anchor, anchor + '''
    print('#include "NativeHooks.h"')
    print('extern "C" HRESULT OfflinePresent(IDXGISwapChain*,UINT,UINT,UINT);')
    print('extern "C" HRESULT OfflinePresent1(IDXGISwapChain1*,UINT,UINT,const DXGI_PRESENT_PARAMETERS*,UINT);')
''')
    return text.replace(method, method+f'''
        # Use only the objects already owned by this single-thread replay.
        replay_methods = {sorted(commands)!r}
        name = method.name
        if (name,interface.name) in replay_methods or (name,interface.name)==('Present1','IDXGISwapChain1'):
            args = ['_this'] + list(method.argNames())
            target = 'FrameBridge_' + name
            if name in ('Present','Present1'):
                target = 'Offline' + name
                args.append('call.no')
            lhs = '' if method.type is stdapi.Void else '_result = '
            print('    '+lhs+target+'('+', '.join(args)+');')
            return
''')

update('CMakeLists.txt', standalone)
update('thirdparty/CMakeLists.txt', deps)
# Select the upstream no-op branch. The offline process keeps its own name.
update('retrace/process_name.cpp', lambda t: re.sub(r'^#elif defined\(_WIN32\).*','#elif 0',t,flags=re.M))
update('retrace/dxgiretrace.py', connect)
update('retrace/CMakeLists.txt', player)
