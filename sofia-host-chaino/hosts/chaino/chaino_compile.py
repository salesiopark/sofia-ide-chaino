"""Chaino compiler adapter. Resolve aliases before SFC serialization, never rewrite project files."""
import argparse
import json
from pathlib import Path
import re
import sys
import zlib
sys.path.insert(0, str(Path(__file__).resolve().parent))
from chaino_image import package

PROFILES = ('hana', 'oled', 'pico')
MODULE_RPC_PROTOCOL = 2  # v2: multi-return JSON array responses ([v1, v2, ...])
RESERVED = {'Chaino', 'Hana', 'Oled', 'Rp2040', 'Rp2350', 'GRB', 'RGB', 'GRBW', 'RGBW',
            'OLED_ON', 'OLED_OFF', 'init', 'close', 'getAddr', 'setAddr', 'who', 'isLocal',
            'getVersion', 'ping', 'tempC', 'main'}


def settings(path):
    result, classes = {}, {}
    if not path.is_file():
        return result, classes
    tree = parse_source(path.read_text(encoding='utf-8-sig'), path.name)
    for node in tree.stats:
        if isinstance(node, A.ClassDecl):
            classes[node.name] = node
        if not isinstance(node, A.Local) or not node.const:
            continue
        for key, val in zip(node.names, node.exprs):
            if key not in ('HOST', 'MODULE', 'BOARD', 'VERSION', 'EXPORTS', 'DRIVER', 'MODULE_ID'):
                continue
            if key == 'EXPORTS' and isinstance(val, A.ListLit) and all(isinstance(v, A.String) for v in val.items):
                result[key] = [v.value for v in val.items]
            elif isinstance(val, A.String) and key != 'EXPORTS':
                result[key] = val.value
            else:
                raise CompileError(path.name, node.line, f'{key} requires a literal value')
    return result, classes


def public_name(name):
    VM.check_name_text(name)
    if len(name) > 40 or name.startswith('_') or name in RESERVED:
        raise ValueError(f'reserved or invalid public name: {name}')
    return name


def fingerprint(api):
    # Only identifiers and the public contract go on the wire, not release/build names.
    body = json.dumps([api['id'], api['methods'], api.get('protocol', MODULE_RPC_PROTOCOL)],
                      separators=(',', ':'), sort_keys=True)
    return zlib.crc32(body.encode())


def check_api(api):
    if not isinstance(api, dict) or api.get('protocol') != MODULE_RPC_PROTOCOL:
        raise ValueError('unsupported module API protocol')
    public_name(api.get('name'))
    if not isinstance(api.get('id'), str) or not re.fullmatch(r'[a-zA-Z0-9_.-]{1,80}', api['id']):
        raise ValueError('invalid module ID')
    methods = api.get('methods')
    if not isinstance(methods, list) or not 1 <= len(methods) <= 32:
        raise ValueError('EXPORTS must list 1..32 methods')
    names = set()
    for pair in methods:
        if not isinstance(pair, list) or len(pair) != 2:
            raise ValueError('invalid API entry')
        name, count = pair
        public_name(name)
        if name in names or type(count) is not int or not 0 <= count <= 8:
            raise ValueError(f'duplicate method or invalid arity: {name}')
        names.add(name)
    if api.get('hash') != fingerprint(api):
        raise ValueError('API fingerprint mismatch')
    return api


def local_api(cfg, classes, require_exports):
    name = public_name(cfg['MODULE'])
    driver = cfg.get('DRIVER', name + 'Driver' if name + 'Driver' in classes else name)
    VM.check_name_text(driver)
    if driver not in classes or driver.startswith('_'):
        raise ValueError(f'missing public implementation class {driver} in init.sf')
    methods = {fn.name: fn for fn in classes[driver].methods}
    exports = cfg.get('EXPORTS')
    if exports is None:
        if require_exports:
            raise ValueError("firmware requires const EXPORTS = {'method', ...} in init.sf")
        # Local-only convenience. No wire API is generated without an explicit allowlist.
        return None, driver
    api = dict(name=name, id=cfg.get('MODULE_ID', name), version=cfg.get('VERSION', '1.0.0'),
               protocol=MODULE_RPC_PROTOCOL, methods=[])
    for method in exports:
        fn = methods.get(method)
        if not fn or fn.vararg or any(d is not None for d in fn.defaults):
            raise ValueError(f'EXPORTS requires a fixed-arity method: {method}')
        api['methods'].append([method, len(fn.params)])
    api['hash'] = fingerprint(api)
    return check_api(api), driver


def wrapper(api, driver=None):
    """One public type, different implementation targets. Method zero opens, 255 closes."""
    name, key = api['name'], api['hash']
    imports = 'import chaino as ch\nimport json\n'
    if driver:
        imports += f'import init ({driver} as _Driver)\n'
    local_open = 'self._device = _Driver()' if driver else f"ch.moduleCall(0, {key}, 0, '[]')"
    local_close = 'self._device = nil' if driver else f"pcall(func() ch.moduleCall(0, {key}, 255, '[]') end)"
    code = imports + f"""
let _opened = {{=}}
class {name}(ch.Chaino)
    let _device = nil
    let _active = false
    let _exitId = nil
    func init(addr = nil)
        if addr == nil then
            super.init()
        else
            super.init(addr)
        end
        let k = self.getAddr()
        if _opened:has(toStr(k)) then error('device already open') end
        if self.isLocal() then
            {local_open}
        else
            ch.moduleCall(k, {key}, 0, '[]')
        end
        _opened[toStr(k)] = true
        self._active = true
        let ok, eid = pcall(func() return ch.onDeviceExit(func() self.close() end) end)
        if not ok then
            self.close()
            error(eid)
        end
        self._exitId = eid
    end
    func close()
        if not self._active then return end
        let eid = self._exitId
        self._exitId = nil
        if eid ~= nil then pcall(func() ch.onDeviceExit(eid) end) end
        let k = self.getAddr()
        self._active = false
        _opened:remove(toStr(k))
        if self.isLocal() then
            {local_close}
        else
            pcall(func() ch.moduleCall(k, {key}, 255, '[]') end)
        end
        super.close()
    end
"""
    for index, (method, count) in enumerate(api['methods'], 1):
        params = ', '.join(f'p{i}' for i in range(count))
        direct = f'if self.isLocal() then return self._device.{method}({params}) end' if driver else ''
        code += f"""    func {method}({params})
        if not self._active then error('device is closed') end
        {direct}
        let response = ch.moduleCall(self.getAddr(), {key}, {index}, json.encode({{{params}}}))
        if response ~= '' then return unpack(json.decode(response)) end
    end
"""
    return code + 'end\n'


def service(api, driver):
    code = f"""import chaino as ch
import json
import init ({driver} as _Driver)
let _device = nil
func _dispatch(op, payload)
    if op == 0 then
        if _device ~= nil then error('device already open') end
        _device = _Driver()
        return ''
    end
    if _device == nil then error('device is closed') end
    if op == 255 then
        _device = nil
        return ''
    end
    let args = json.decode(payload)
"""
    for index, (name, count) in enumerate(api['methods'], 1):
        params = ', '.join(f'args[{i}]' for i in range(count))
        code += f"""    if op == {index} then
        if len(args) ~= {count} then error('bad argument count') end
        let values = {{ _device.{name}({params}) }}
        if len(values) == 0 then return '' end
        return json.encode(values)
    end
"""
    return code + """    error('unknown module method')
end
ch.bindModule(_dispatch)
"""


def aliases(vm):
    for module, names in [('hana', ['Hana']), ('oled', ['Oled', 'ON', 'OFF']),
                          ('rpp', ['Rp2040', 'Rp2350', 'GRB', 'RGB', 'GRBW', 'RGBW'])]:
        target = vm.host_modules.get(module)
        if not target:
            continue
        for item in names:
            alias = 'OLED_' + item if item in ('ON', 'OFF') else item
            if target.has_export(item) and not vm.host_modules['chaino'].has_export(alias):
                vm.alias_member('chaino', alias, target, item)


def compile_project(args):
    root, rel = start_file(args.source)
    base = Path(root)
    vm = VM(root, lib_dirs=args.lib_dir)
    ListHost.from_file(args.host_list).setup(vm)
    aliases(vm)
    cfg, classes = {}, {}
    prelude = None
    if rel == 'main.sf' or args.firmware:
        cfg, classes = settings(base / 'init.sf')
        if (base / 'init.sf').is_file():
            prelude = 'init.sf'
            if cfg.get('HOST', 'chaino') != 'chaino':
                raise ValueError('init.sf HOST must be chaino')
            if (base / 'config.sf').is_file():
                old, _ = settings(base / 'config.sf')
                if old.get('HOST', 'chaino') != 'chaino':
                    raise ValueError('conflicting HOST in config.sf and init.sf')
                print('warning: config.sf:1: init.sf takes precedence over config.sf', file=sys.stderr)
    local, driver = None, None
    extensions = []
    if 'MODULE' in cfg:
        local, driver = local_api(cfg, classes, args.firmware)
    if args.firmware:
        if not local or cfg.get('BOARD') not in PROFILES:
            raise ValueError('custom firmware requires MODULE, BOARD and EXPORTS')
        if not vm.host_modules['chaino'].has_export('bindModule'):
            raise ValueError('update base firmware and hostlist first')
        data = vm.compile_program('<service>.sf', prelude=prelude, entry_source=service(local, driver))
        package(base, cfg['BOARD'], local, data)
        return
    apis = {}
    if args.device_api:
        installed = check_api(json.loads(args.device_api))
        if not local or installed['id'] != local['id']:
            apis[installed['name']] = installed
    for path in sorted((base / 'api').glob('*.api')):
        if path.stat().st_size > 4096:
            raise ValueError(f'API too large: {path.name}')
        api = check_api(json.loads(path.read_text(encoding='utf-8-sig')))
        name = api['name']
        if name in apis and apis[name]['hash'] != api['hash']:
            raise ValueError(f'conflicting module {name}')
        apis[name] = api
    if local:
        if local['name'] in apis and apis[local['name']]['id'] != local['id']:
            raise ValueError('module name already used by a different provider')
        if local['name'] in apis and apis[local['name']]['hash'] != local['hash']:
            raise ValueError('project API differs from imported module')
        apis[local['name']] = local
    for name, api in apis.items():
        if not vm.host_modules['chaino'].has_export('moduleCall'):
            raise ValueError('custom modules require a newer Chaino host')
        extensions.append(('chaino', name, wrapper(api, driver if api is local else None)))
    bindings = [('chaino', cfg['MODULE'], driver)] if driver and not local else []
    data = vm.compile_program(rel, prelude=prelude, extensions=extensions, bindings=bindings)
    for warning in vm.warnings:
        print('warning:', warning, file=sys.stderr)
    write_program(args.save, data, vm.modules.values())
    print(f'{args.save}: {len(data)} bytes')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('compiler')
    parser.add_argument('--host-list', required=True)
    parser.add_argument('--lib-dir', action='append', default=[])
    parser.add_argument('--device-api')
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--save')
    mode.add_argument('--firmware', action='store_true')
    parser.add_argument('source')
    args = parser.parse_args()
    sys.path.insert(0, str(Path(args.compiler).resolve().parent))
    global VM, A, parse_source, start_file, ListHost, CompileError, write_program
    from run import VM, start_file, ListHost, run_big_stack, write_program
    from sofia import ast as A
    from sofia.parser import parse_source
    from sofia.errors import CompileError, CompileErrors
    try:
        run_big_stack(lambda: compile_project(args))
    except (CompileError, CompileErrors, OSError, ValueError) as exc:
        print(str(exc) if isinstance(exc, (CompileError, CompileErrors)) else f'init.sf:1: {exc}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
